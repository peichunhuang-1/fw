[fw 教學](../README.md) › 概念

# 控制迴圈：sampler 與 group

控制迴圈要求「讀回授 → 計算 → 控制 → 致動」每個週期依序跑完，週期固定。一般的 block 各自經佇列分派到 worker，順序與延遲都不保證，抖動也看不到。**group** 讓同一框的幾個 block 在 group 自己的執行緒上，每個週期依序執行一次；週期的起點是 **sampler**。

## Sampler

sampler 每次被呼叫取一筆、`ctx.emit` 後就返回，不自己跑迴圈。檔案放在 `samplers/`：

**`samplers/encoder/encoder.cpp`**

```cpp
#include <chrono>

#include "fw/fw.hpp"
#include "types/serial_bus.hpp"

namespace {
void encoder(fw::SampleContext& ctx, fw::Write<SerialBus> bus) {
    ctx.emit("joints", bus->read_joints(), ctx.now());
}
}  // namespace

FW_REGISTER_SAMPLER(encoder,
    RESOURCES(("bus", SerialBus, write)),
    OUTPUTS(("joints", JointState)),
    PERIOD(std::chrono::milliseconds(2)));
```

- 函式的參數：`fw::SampleContext&`，再依序是 `INPUTS`（只有 latest）與 `RESOURCES`。需要狀態時用 `FW_REGISTER_SAMPLER_CLASS` 與 `ON_SAMPLE(&Cls::fn, USES(...))`，可以有生命週期回呼
- `SampleContext`：`now()` 是這個週期開始的 ROS 時間；`emit(埠, 值, 時間戳記)` 每個輸出每次最多送一筆；資料有限（模擬、讀檔）時呼叫 `eos()`，這次送的照送，之後不再呼叫
- **group 外**：框架給它一條自己的執行緒，依週期呼叫。週期取圖上的 `period:`，沒寫時取註冊的 `PERIOD`，兩者都沒有是載入錯誤。下游照一般方式分派，行為等同週期性的 driver
- **group 內**：由 group 每週期呼叫，`PERIOD` 與 `period:` 不用

```yaml
enc:  { sampler: encoder }               # group 外：每 2ms（註冊的 PERIOD）
enc2: { sampler: encoder, period: 5ms }  # group 外：圖上改週期
```

讀取會阻塞、等待事件而沒有固定週期的來源（相機、LiDAR、讀檔），仍然用 [driver](driver.md)。

## Group

```yaml
groups:
  arm_loop:
    period: 2ms
    blocks: [encoder, pid, motor]   # 順序不拘
    jitter_warn: 10%                # 選填，預設 10%
    rt_priority: 80                 # 選填：SCHED_FIFO 1..99
    cpu: 3                          # 選填：綁定的 CPU
```

每個週期：sampler 先取樣，其他成員再依 group 內 trigger 連線的順序，各自處理這個週期收到的資料，全部在 group 的執行緒上依序完成。

- 成員送到 group 內的資料在同一週期內處理；送到 group 外的（tap、記錄、其他 block）照一般方式分派，不影響週期
- 成員的 latest 輸入可以來自任何地方（目標點、參數）；trigger 輸入只能來自同一 group。effector 的緊急停止輸入例外：它可以來自任何地方，而且一到就處理，不等下一個週期
- 週期用 ROS 時鐘；落後超過一個週期時跳過，不追趕
- 成員要用的資源被別人持有時，group 在自己的執行緒上等，等待時間算進這個週期
- 成員拋出例外：這個週期剩下的成員不跑，group 內的 effector 立即 `SAFE_STOP(error)`（[Effector](effector.md#safe_stop)）
- 任一 sampler 呼叫 `eos()`：group 跑完這個週期後停止，所有成員依一般規則結束
- 停止時先停 group，等進行中的週期跑完；成員還沒處理的命令丟棄，group 內的 effector `SAFE_STOP(deactivate)`
- `rt_priority`、`cpu` 只套用到 group 的執行緒；沒有權限時警示一次，以一般排程繼續（權限的設定見[優先權與崩潰處理](boxes-ros.md#優先權與崩潰處理)）

**成員的限制**（`fw check` 的錯誤）：同一框、每個 block 只在一個 group；成員是 sampler、algorithm 或 effector（driver 自己跑迴圈，group 無法每週期呼叫它，請改寫成 sampler）；成員不能有自己的時序：`PERIOD` / `ON_PERIOD`、`CALLS`、`SERVES`、`ON_SYNC`；至少一個 sampler。

## 抖動與超時

每個週期量測兩件事，記在統計的 `groups`，顯示在畫布上 group 的節點與詳情面板：

- **起始延遲**：實際開始與排定時間之差；超過 `jitter_warn × period` 計入 `late_starts` 並警示
- **執行時間**：整個週期跑完的時間；超過 `period` 計入 `overruns` 並警示

同一種警示每秒最多一則，不改變健康狀態。模擬時間下不量測（`lossless` 重播時時鐘會停住，延遲沒有意義）。

## 在編輯器裡建立

選取 sampler 與其他成員，右鍵或面板的 `New group…`，依序回答名稱、週期、`jitter_warn`、`rt_priority`、`cpu`；選的 block 不能組成 group 時立即說明原因。建立後，圖的分頁把 group 收合成一個節點，標題是名稱與週期；節點上的 port 寫成 `block.port`，從這裡連線就是連到該成員；只顯示在 group 分頁裡接到外框側邊的 port，以及已經連到 group 外的 port。只在成員之間的連線收在節點裡。圖檔不變，成員仍寫在 box 的 `blocks:`。

- 拖曳節點：成員一起移動
- 把 block 拖到節點上：加入 group
- 點節點：詳情面板，可修改設定，或按 `Remove group` 只刪除 group（成員保留）
- 選取節點按 Delete：刪除 group 與它的所有成員，以及成員的連線
- 雙擊節點：開啟 group 的分頁，只顯示成員與成員之間的連線；這裡的 **Auto layout** 只重排成員，group 在圖上的位置不變。在這裡 block 拖到哪裡都只是移動；點 block，在詳情面板按 `Take out` 移出 group
- 在 group 分頁決定對外的 port：把成員的輸入拉到外框左側的 `+`、輸出拉到右側的 `+`，它就出現在節點上；選取那條線按 Delete 即收回。已連到 group 外的 port 一定顯示（斜體），要先刪掉外面的連線。接點對齊它所接的 port 的高度，跟著 block 沿側邊移動；分頁的 Auto layout 把接點當作外框側邊的 port 一起排，讓它們的線不穿過其他 block。這項選擇存在圖的 `.layout.json`，不在圖檔裡
