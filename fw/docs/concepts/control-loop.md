[fw 教學](../README.md) › 概念

# 控制迴圈：group

控制迴圈要求「讀回授 → 計算 → 控制 → 致動」每個週期依序跑完，週期固定。一般的 block 各自經佇列分派到 worker，順序與延遲都不保證，抖動也看不到。**group** 讓同一框的幾個 block 在 group 自己的執行緒上，每個週期依序執行一次，就像 ros2_control 的 read → update → write：group 就是這個迴圈的時鐘。

## Group

```yaml
groups:
  arm_loop:
    period: 2ms
    blocks: [arm, pid, motors]      # 順序不拘
    jitter_warn: 10%                # 選填，預設 10%
    rt_priority: 80                 # 選填：SCHED_FIFO 1..99
    cpu: 3                          # 選填：綁定的 CPU
```

每個週期，全部在 group 的執行緒上：

1. 讀 group 內的 [device](device.md)：呼叫每個 device 的 `ON_READ`，送出它讀到的值
2. 呼叫成員的 `PERIOD` / `ON_PERIOD` 處理函式，每個週期一次
3. 成員依 group 內 trigger 連線的順序，各自處理這個週期收到的資料。致動者送給 device 的值當場寫入，在同一個週期內完成

```yaml
blocks:
  arm:    { device: ArmBus }        # 讀關節角度、寫力矩
  pid:    { algorithm: JointPid }
  motors: { algorithm: ArmMotors }  # 致動者：限制、SAFE_STOP
edges:
  - arm.joints  -> pid.joints
  - pid.torque  -> motors.cmd
  - motors.out  -> arm.cmd
```

- 在 group 內，`PERIOD` / `ON_PERIOD` 的意思是每個週期呼叫一次，註冊時寫的週期不使用。所以沒有回授的開迴路 group 也能成立：有 `ON_PERIOD` 的軌跡產生器 → 致動者 → device
- group 內的 device 每個週期讀一次，`PERIOD` 與 `period:` 不用。group 外的 device 在自己的執行緒上依週期讀取（[Device](device.md#device)）
- 成員送到 group 內的資料在同一週期內處理；送到 group 外的（tap、記錄、其他 block）照一般方式分派，不影響週期
- 成員的 latest 輸入可以來自任何地方（目標點、參數）；trigger 輸入只能來自同一 group，所以 group 內的 device 只由 group 寫入。致動者的緊急停止輸入例外：它可以來自任何地方，而且一到就處理，不等下一個週期，停止值也當場寫進 device
- 週期用 ROS 時鐘；落後超過一個週期時跳過，不追趕
- 成員要用的資源被別人持有時，group 在自己的執行緒上等，等待時間算進這個週期。設了 `rt_priority` 時，框的 worker 在這段等待期間以僅次於 group 的優先權執行，所以機器再忙，也只等到持有資源的處理函式做完為止；這段時間有多長由那個處理函式決定，持有共用資源的處理函式要短
- 成員拋出例外：這個週期剩下的成員不跑，group 內的致動者立即 `SAFE_STOP(error)`，停止值在同一個週期內寫入（[SAFE_STOP](device.md#safe_stop)）
- device 的讀取呼叫 `eos()`：group 跑完這個週期後停止，所有成員依一般規則結束
- 停止時先停 group，等進行中的週期跑完；成員還沒處理的命令丟棄，group 內的致動者 `SAFE_STOP(deactivate)`
- `rt_priority`、`cpu` 只套用到 group 的執行緒（其他執行緒只有在 group 正等著它的那一刻，才暫時得到 group 的優先權）；沒有權限時警示一次，以一般排程繼續（權限的設定見[優先權與崩潰處理](boxes-ros.md#優先權與崩潰處理)）

**成員的限制**（`fw check` 的錯誤）：同一框、每個 block 只在一個 group；成員是 device 或 algorithm（driver 自己跑迴圈，group 無法每週期呼叫它，它讀的東西應該寫成 device）；除了 `PERIOD` 之外不能有自己的時序：`CALLS`、`SERVES`、`ON_SYNC`、`SYNC_TIMEOUT`；至少一個每週期都會執行的成員（會讀的 device，或有 `PERIOD` 的成員），否則沒有任何成員會被執行。

## 抖動與超時

每個週期量測下列幾件事，記在統計的 `groups`，顯示在畫布上 group 的節點與詳情面板：

- **起始延遲**：週期真正開始執行（執行緒被排到之後）與排定時間之差；超過 `jitter_warn × period` 計入 `late_starts` 並警示
- **執行時間**：整個週期跑完的時間；超過 `period` 計入 `overruns` 並警示
- **錯過的週期**（`skipped`）：落後超過一個週期而跳過的週期數，整次執行累計
- **最長間隔**（`longest_gap`）：兩次週期開始之間最長的時間，包含使週期被跳過的停頓。group 內致動者的 `WATCHDOG` 看的就是這段時間：最長間隔超過 watchdog 的時間，它就會觸發

同一種警示每秒最多一則，不改變健康狀態。

作業系統喚醒執行緒需要一點時間。為了不讓它算進起始延遲，group 的執行緒會比排定時間早一點醒來，醒著等到時間再開始。提早多少依最近幾次喚醒晚了多久決定，最多是週期的 5%，所以最多會占用一個 CPU 核心的 5%。機器滿載時，沒有即時優先權的 group 會在醒著等的時候失去 CPU；它接下來的 1000 個週期就改成睡到排定時間，之後再試一次。

錯過週期幾乎都是執行緒被延遲喚醒，而不是成員算太久（執行時間很短）。機器的 CPU 滿載時，一般排程的 group 可能一次被延後數十毫秒：在 16 核的 Linux 上以 32 個忙迴圈佔滿 CPU，10ms 的 group 約 30 秒內錯過 6 個週期、最長延後 43.6ms；設 `rt_priority: 80` 後最長延後 0.015ms、沒有錯過。控制迴路請設 `rt_priority`。在 VM（例如 macOS 的 Docker Desktop）裡，整個 vCPU 可能被主機暫停，`rt_priority` 無法排除這種停頓：在 Mac 的 Docker Desktop 上，10ms 的 group 每 60 秒錯過 1–6 個週期、最長間隔 25–29ms；設 `rt_priority: 80`（執行緒確實為 SCHED_FIFO）後錯過 0–17 個、最長間隔 18–83ms，沒有改善。VM 適合開發；控制迴路的時間請在實機上確認。模擬時間下不量測（`lossless` 重播時時鐘會停住，延遲沒有意義）。

## 在編輯器裡建立

選取 group 的成員（device 與 algorithm），右鍵或面板的 `New group…`，依序回答名稱、週期、`jitter_warn`、`rt_priority`、`cpu`；選的 block 不能組成 group 時立即說明原因。建立後，圖的分頁把 group 收合成一個節點，標題是名稱與週期；節點上的 port 寫成 `block.port`，從這裡連線就是連到該成員；只顯示在 group 分頁裡接到外框側邊的 port、已經連到 group 外的 port、`FW_HARDWARE` 的輸入（只有機器人的硬體能接，robot 節點不在 group 的分頁裡），以及 Sim 下 device 要綁到世界的 port（[模擬](sim.md)）。只在成員之間的連線收在節點裡。圖檔不變，成員仍寫在 box 的 `blocks:`。

- 拖曳節點：成員一起移動
- 把 block 拖到節點上：加入 group
- 點節點：詳情面板，可修改設定，或按 `Remove group` 只刪除 group（成員保留）
- 選取節點按 Delete：刪除 group 與它的所有成員，以及成員的連線
- 雙擊節點：開啟 group 的分頁，只顯示成員與成員之間的連線；這裡的 **Auto layout** 只重排成員，group 節點在圖上的位置、port 順序與連線都不變（port 照圖檔的順序排）；反過來，在圖上移動 group 或按 Auto layout，分頁裡的排列與連線也不變。在這裡 block 拖到哪裡都只是移動；點 block，在詳情面板按 `Take out` 移出 group
- 在 group 分頁決定對外的 port：把成員的輸入拉到外框左側的 `+`、輸出拉到右側的 `+`，它就出現在節點上；選取那條線按 Delete 即收回。已連到 group 外的 port 一定顯示（斜體），要先刪掉外面的連線。接點對齊它所接的 port 的高度，跟著 block 沿側邊移動；分頁的 Auto layout 把接點當作外框側邊的 port 一起排，讓它們的線不穿過其他 block。這項選擇存在圖的 `.layout.json`，不在圖檔裡
