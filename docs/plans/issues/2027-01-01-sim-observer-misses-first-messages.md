# 測試 `fw_isaac_mock.s7_unseen` 偶發失敗：旁聽的測試漏收框開頭的訊息

> 狀態：**已修正（2027-01-01）**。是測試的假設錯，框架沒有漏送。lockstep 只等世界與框，不等旁聽者；框啟動後最先送出的幾則，旁聽者大約每一百次啟動漏收一次。`fw_isaac_mock.s7` 改為先聽到框，再請世界重來，只逐步比對後兩輪；`fw_sim_lockstep` 改為由框保留讀值（`transient_local`）。[2026-12-20 那筆](2026-12-20-sim-lockstep-readings-late.md)的第二次出現是同一個原因。

## 現象

本機壓測（2027-01-01，`docker/stress.sh`，2 核、兩項並行、每項 10 次；amd64、Cyclone DDS 0.10.5；分支沒有改到 `src/` 與 `include/`）：68 項中只有 `fw_isaac_mock.s7_unseen` 失敗一次。

```text
FAIL: s7: epoch 0: one command per truth step (6002 steps; 1 without one, [0.002]; 0 with several, [])
ok:   s7: the world's truth is the same in both epochs, step for step (6001 steps; all alike)
FAIL: s7: fw's commands are the same in both epochs (6000 compared)
```

少的是第 1 步的命令。但兩輪世界的 truth 逐步相同，所以世界收到了這個命令，也在對的那一步生效；漏收的只有測試自己的節點。世界與框的 log 都沒有遺失回報。

## 原因

測試用自己的節點訂閱 `/r1/wheels/cmd`。它是旁聽者：協定只讓世界與框互相等待，沒有人等它。命令是 reliable、volatile，旁聽者準備好之前送出的，之後不會補。

寫了一個暫時的程式來量：世界（mock）與旁聽者一直開著，框反覆啟動，每次比對旁聽者收到的第一個命令是哪一步。

| 環境 | 啟動次數 | 旁聽者漏收開頭 | 世界漏收 |
|---|---|---|---|
| 2 核，4 組並行 | 480 | 3 次（最多 3 則） | 0 |
| 2 核，4 組並行，框開著 DDS 追蹤 | 720 | 19 次（最多 5 則） | 0 |
| 2 核，8 組並行 | 1200 | 5 次（各 1 則） | 0 |
| 2 核，8 組並行，旁聽者開著 DDS 追蹤 | 800 | 9 次（各 1 則） | 0 |
| 28 核，6 組並行 | 1200 | 10 次（最多 6 則） | 0 |

從追蹤看，漏收有兩種：

1. **框送出時還不知道有這個旁聽者**（框的追蹤 19 次中的 13 次）。框寫出幾則之後才得知旁聽者的訂閱，旁聽者就剛好漏掉幾則。例如某次框在 0–3.6 ms 寫出 5 個命令，4.1 ms 才得知旁聽者，旁聽者收到的第一個就是第 6 個。這時 ROS graph 上也還沒有它，所以框就算願意等，也不知道要等誰。
2. **兩端都已配對，第一則仍然遺失**（旁聽者的追蹤 9 次中的 8 次）。Cyclone DDS 的 reliable 訂閱在看到發布者的第一個 heartbeat 之前不收資料（`q_receive.c` 的 `handle_regular`），而 volatile 的訂閱從第一個 heartbeat 說的「目前最後一筆」之後開始（`handle_Heartbeat`）。發布者一建立就會送出說自己還是空的 heartbeat，但旁聽者要再過 0.02–3.3 ms 才認識這個發布者，所以丟掉了它。接著第一則資料到了：還沒看過 heartbeat，拒收；同一個封包裡的 heartbeat 再把起點設在這一則之後。旁聽者會要求重送，但要求在幾十微秒內就到，比框記下「已送出」還早，框沒有重送；下一則到了之後就不再補。

所以旁聽者無法從配對數知道自己準備好了，兩端的都不夠。能證明的只有兩件事：已經收到過這個發布者的訊息，或發布者會保留訊息給晚到的人（`transient_local`）。

## 重現與修正

- **確定的重現：** 讓 s7 等車子動了（第一個命令已經生效）才訂閱命令。舊的比對方式 4 次執行全部失敗，失敗的是同樣的兩項（少了第 1、2 步的命令，世界的 truth 相同）。
- **`check_fw_isaac.py`（s7、s7_unseen）：** 命令的 topic 由框的模擬橋接發布，QoS 是協定定的，不能改成保留。所以第一輪只用來讓節點聽到框：收到命令、且世界走了 1.5 s 之後請世界重來，再跑兩輪 12 s，逐步檢查與比對的是這兩輪。第一輪從聽到的那一步起也與第二輪比對，所以「剛連上」與「reset 之後」結果相同仍在檢查之內。
- **`check_fw_sim_lockstep.py`：** 讀值的 topic 是測試自己的圖，改為 `qos: { durability: transient_local, depth: 10000 }`，每次執行都用新的訂閱。
- **兩個測試都刻意晚訂閱：** 每次執行都漏掉開頭，而不是一百次才一次；修正若被拿掉，測試每次都會失敗。
- `fw_sim_lockstep` 的比對從第一筆讀值開始，所以有同樣的問題。[2026-12-20 那筆](2026-12-20-sim-lockstep-readings-late.md)的第二次出現（第一筆晚了 10 ms，世界與框都沒有遺失）就是它。第一次出現晚了 1.38 s，也說得通但沒有證據：Cyclone DDS 每 8 s 才重新宣告一次自己，宣告的封包掉了一個，認識對方就會晚這麼多。

## 沒有改的

- **框的第一個 done 與第一個命令**也是 reliable、volatile，也在發布者建立後不久送出，原因 2 理論上同樣會發生：done 遺失時世界會一直停在第 0 步，命令遺失時世界等滿 `step_timeout`。上表 4400 次啟動中世界一次也沒有漏收，所以先不動。真的遇到時，done 可以在世界沒有前進時重送（世界以 launch、box、`k` 辨認，重複無害）。
- 協定（[sim-protocol.md](../../../fw/docs/reference/sim-protocol.md) 的 lockstep 規則 2）寫的是世界對命令 topic 的訂閱「已配對」，框實際檢查的是 ROS graph 上有訂閱者（`src/ros/sim_world.cpp` 的 `wait_matched`）。同一個 topic 上有旁聽者時，這個等待可能提早結束；[2026-12-18 那筆](2026-12-18-sim-first-done-lost.md)已列為已知限制。

## 驗證

- 修正後兩個測試都通過，Cyclone DDS 與 Fast DDS 皆然。s7 另外試過世界以 realtime 開啟、由框的 hello 轉為 lockstep，也通過。對真的 Isaac 世界（`docker/isaac_smoke.sh s7`）還沒有跑；那裡會比以前多 reset 一次。
- 反證：只拿掉修正、保留「晚訂閱」，`fw_isaac_mock.s7`、`s7_unseen`、`fw_sim_lockstep` 每次都失敗。
- 壓測（`docker/stress.sh 40`，2 核、兩項並行）：`fw_isaac_mock.s7`、`s7_unseen`、`fw_sim_lockstep` 各 40 次，120 次全部通過。同一個腳本的其他階段（s1、s2、s3、s5、s6）各 5 次也全部通過。修正前每次啟動漏收的機會約百分之一，而 `fw_sim_lockstep` 一次執行會啟動框好幾次。
