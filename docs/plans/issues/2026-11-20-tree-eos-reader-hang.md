# job 模式不結束：行為樹讀取資源、下游的 block 寫入同一資源

> 狀態：**已修正（2026-11-20，已在 `main`）**。樹改用自己的 EOS 狀態機，halt 不等它讀的資源，`fw check` 的 R6 與執行期使用同一份規則；報告中的三張圖都能結束，葉節點維持 `read`（`policy: versioned` 也適用），「目前的繞過方式」不再需要。紀錄見框架計畫 §6「樹的 EOS 狀態機」（`docs/plans/framework/06-reviews-and-todo.md`），規則見 §4.13 的 EOS 補定與 `fw/docs/concepts/behavior-tree.md`「EOS 之後」，實作計畫 `docs/plans/2026-11-20-gitnexus-plan-tree-eos-state-machine.md`。
> 以下是回報時的原文（原檔名 `issue_report.md`）。

## 摘要

`mode: job` 的圖中，如果一個**行為樹 block 以 `read` 使用資源 R**，而它經由 `trigger` 連線送資料給**寫入 R 的 block**，那麼資料全部處理完之後，框不會結束：始終沒有出現 `every block has ended (EOS)`，只能用 Ctrl-C 停止。

- 同一張圖，只要把樹的葉節點改宣告為 `write`，就能正常結束。
- 讀取者改成一般的 algorithm，也能正常結束。

`fw check` 對這張圖回報 `ok`，沒有任何警告。

## 環境

- fw 0.1.0（`/opt/fw`），ROS 2 Humble
- Raspberry Pi 5（4 核），Linux 6.18.50+rpt-rpi-2712

## 最小重現

以 `fw new bt_eos_repro` 建立專案，再加入或修改下列檔案。

### `drivers/example_count/example_count.cpp`（修改）

這是 `fw new` 產生的 `example_count`，只有一處改動：把埠的型別改成 `std::int32_t`。原因是樹檔的埠只接受 `fw/int32`，不接受 `fw/int`。

```cpp
// Counts to 20, then EOS (fw new's example_count, the port as fw/int32 so a tree can take it)
#include <chrono>
#include <cstdint>

#include "fw/fw.hpp"

namespace {
void example_count(fw::DriverContext& ctx) {
    for (int k = 1; k <= 20; ++k) {
        if (!ctx.sleep_period(std::chrono::milliseconds(100))) return;
        ctx.emit("n", std::int32_t(k), fw::Time{static_cast<std::int64_t>(k) * 100000000});
    }
    ctx.eos();
}
}  // namespace

FW_REGISTER_DRIVER(example_count, OUTPUTS(("n", std::int32_t)));
```

`algorithms/example/example_print.cpp` 的 `on_n` 參數和 `INPUTS` 中的 `int` 也要改成 `std::int32_t`，否則型別對不上。

### `types/counter.hpp`

```cpp
#pragma once
#include "fw/fw.hpp"

namespace repro {
struct Counter {
    int total = 0;
};
}  // namespace repro

FW_REGISTER_TYPE(repro::Counter, "repro/Counter")
```

### `algorithms/repro/repro.cpp`

```cpp
#include <cstdint>
#include <cstdio>

#include "fw/fw.hpp"
#include "types/counter.hpp"

namespace {

// Writer of R: an algorithm, one call per m
void writer(const std::int32_t& m, fw::Write<repro::Counter> r) {
    r->total += m;
    std::printf("writer: %d total %d\n", m, r->total);
    std::fflush(stdout);
}

// Reader of R as a tree leaf: forwards n to the writer
fw::bt::Status read_leaf(const std::int32_t& n, fw::Read<repro::Counter> r, fw::Optional<std::int32_t>& m) {
    (void)r->total;
    m = n;
    return fw::bt::Status::SUCCESS;
}

// Control 1: the same leaf with R declared write
fw::bt::Status read_leaf_w(const std::int32_t& n, fw::Write<repro::Counter> r, fw::Optional<std::int32_t>& m) {
    (void)r->total;
    m = n;
    return fw::bt::Status::SUCCESS;
}

// Control 2: the reader as an algorithm instead of a tree
void reader(const std::int32_t& n, fw::Read<repro::Counter> r, std::int32_t& m) {
    (void)r->total;
    m = n;
}

}  // namespace

FW_REGISTER_ALGORITHM(writer, INPUTS(("m", std::int32_t, trigger, QUEUE(4, drop_oldest))),
                      RESOURCES(("r", repro::Counter, write)));
FW_REGISTER_BT_ACTION(read_leaf, INPUTS(("n", std::int32_t, latest)), RESOURCES(("r", repro::Counter, read)),
                      OUTPUTS(("m", std::int32_t)));
FW_REGISTER_BT_ACTION(read_leaf_w, INPUTS(("n", std::int32_t, latest)), RESOURCES(("r", repro::Counter, write)),
                      OUTPUTS(("m", std::int32_t)));
FW_REGISTER_ALGORITHM(reader, INPUTS(("n", std::int32_t, trigger, QUEUE(4, drop_oldest))),
                      RESOURCES(("r", repro::Counter, read)), OUTPUTS(("m", std::int32_t)));
```

### `graphs/trees/read_leaf.tree.yaml`

`graphs/trees/read_leaf_w.tree.yaml` 的內容相同，只是把 `read_leaf` 換成 `read_leaf_w`。

```yaml
# One tick per n: read_leaf, which sends m
version: 1
inputs:
  n: { type: fw/int32, mode: trigger, queue: { depth: 4, policy: drop_oldest } }
outputs:
  m: { type: fw/int32 }
resources:
  r: { type: repro/Counter }
root:
  read_leaf: { n: "{n}", m: "{m}" }
```

### `graphs/hang.graph.yaml`

```yaml
# count -> a (tree, R: read) -> b (algorithm, R: write): does not end
version: 1
ros_distro: humble
mode: job
boxes:
  main:
    resources:
      r: { type: repro/Counter }
    blocks:
      count:  { driver: example_count }
      a:      { tree: trees/read_leaf.tree.yaml }
      b:      { algorithm: writer }
edges:
  - count.n -> a.n
  - a.m -> b.m
  - r -> [a.r, b.r]
```

另外兩張對照圖與 `hang.graph.yaml` 只差 block `a` 那一行：

- `graphs/control_write.graph.yaml`：`a: { tree: trees/read_leaf_w.tree.yaml }`
- `graphs/control_algorithm.graph.yaml`：`a: { algorithm: reader }`

## 步驟

```bash
colcon build && source install/setup.bash
fw check graphs/hang.graph.yaml                  # ok (1 box(es), 3 block(s))
timeout -s INT 30 fw launch graphs/hang.graph.yaml
```

## 預期與實際

**預期**：`writer` 處理完 20 筆之後，框回報 `box 'main': every block has ended (EOS)`，`fw launch` 以結束碼 0 自行返回，約 3 秒。對照圖都是這樣。

**實際**：20 筆都處理完了，之後就停住，直到 30 秒時被 `timeout` 以 SIGINT 停止：

```text
[fw_container_main-1] writer: 19 total 190
[fw_container_main-1] writer: 20 total 210
[WARNING] [launch]: user interrupted with ctrl-c (SIGINT)
[INFO] [fw_container_main-1]: sending signal 'SIGINT' to process[fw_container_main-1]
[INFO] [fw_container_main-1]: process has finished cleanly [pid 55281]
```

對照圖 `control_write` 的結尾：

```text
[fw_container_main-1] writer: 20 total 210
[fw_container_main-1] [INFO] [...] [main]: box 'main': every block has ended (EOS)
[INFO] [fw_container_main-1]: process has finished cleanly [pid 55439]
```

## 縮小範圍的結果

以下每一列都實際跑過（逾時 30 至 60 秒），`writer` 都收到全部 20 筆。

| 讀取 R 的 block `a` | 寫入 R 的 block `b` | `a` → `b` 的資料連線 | 結果 |
|---|---|---|---|
| 樹，R `read` | algorithm | 有 | **不結束** |
| 樹，R `read` | 樹 | 有 | **不結束** |
| 樹，R `write` | algorithm 或樹 | 有 | 結束，約 3 秒 |
| algorithm，R `read` | algorithm 或樹 | 有 | 結束，約 3 秒 |
| algorithm，R `read` | algorithm | 有，另加 `b` → `a` 的 `latest` 回饋 | 結束，約 3 秒 |
| 樹，R `read` | algorithm | 無（兩者都直接接 `count.n`） | 結束，約 4 秒 |
| 樹，R `read` | 無 | — | 結束，約 3 秒 |

要同時滿足三個條件才會不結束：

1. 讀取者是行為樹 block；
2. 有 block 寫入同一個資源；
3. 讀取者在寫入者的 `trigger` 上游。

## 推測的原因

這部分是推測，沒有看過 fw 的原始碼。

`docs/concepts/recording.md` 寫道：「使用資源時，寫入者的 `ON_EOS` 先於讀取者」。加上這個重現的條件，兩邊會互相等待：

- `a` 是 R 的讀取者，所以要等 `b` 先結束；
- `b` 是 `a` 的下游，要等 `a` 送出結束訊號才會結束。

algorithm 當讀取者時能正常結束，所以 algorithm 這條路徑似乎已經處理掉這種情況，例如讀取者是寫入者的上游時，就不套用這條順序。行為樹 block 的路徑看起來沒有。

## 期望的處理

以下任一種都可以：

- 行為樹 block 和 algorithm 用相同的判定，讓這張圖能結束；
- 如果這是刻意的限制，就讓 `fw check` 在載入時指出這條等待鏈，例如列入 `ON_EOS is never called: ...` 那一類錯誤，並寫進 `recording.md` 的 job 模式一節。

## 目前的繞過方式

在讀取資源的樹葉節點上，把資源宣告為 `write`，即使它只讀不寫。代價是：

- 每次 tick 都要拿獨占鎖；
- 用在 `policy: versioned` 的資源上時，讀取者就不再能「永不等待」。

我們的情況正是需要 `versioned` 的那種，所以這個繞過方式只能暫時使用。

## 實際遇到的情境

一個 SLAM 專案（ORB-SLAM3 移植）。tracking 的行為樹每幀讀取 `atlas` 資源的快照，自己不寫入；它對地圖的修改以訊息送給 local mapping 的行為樹，由 local mapping 寫入 `atlas`。之後打算把 `atlas` 改成 `policy: versioned`，讓 tracking 讀取時永遠不被擋住。

在 EuRoC V1_02 上，1710 幀全部處理完、軌跡正確，但 job 不會結束。把 tracking 讀取 `atlas` 的那個葉節點改宣告為 `write` 之後，93 秒就正常結束了。
