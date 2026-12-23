[fw 教學](../README.md) › 參考

# 基準測試

fw 的原始碼附有一組基準測試（`fw/bench/`），量測框架本身的即時性、延遲、記憶體與 CPU 成本。本篇說明如何執行、如何比較兩次結果，以及如何判讀報告中的數字。基準測試量測的是框架，不是專案的 block：測試中的 block 只做固定且已知的工作，以便把框架的成本分離出來。

## 前提

- 基準測試隨 fw 的原始碼一起建置，不隨框架安裝。需要 fw 的原始碼與其建置資料夾。
- 必須是 Release 建置。Debug 建置的數字不具比較價值，`run_bench.py` 會拒絕執行（`--allow-debug` 可強制執行，報告會標記）。
- 數字屬於執行的機器。不同機器、不同核心設定或容器內外的結果不能直接比較，報告附有機器的指紋以供判斷。
- 跨框測試（`bench_crossbox`）需要 ROS 2 與 `fw_msgs` 的環境（`source` 工作區的 `install/setup.bash`）。

在容器內執行時，必須給予量測所需的權限，否則對應的案例會標記為 `skipped` 並附原因：

```bash
docker run --cap-add SYS_NICE --ulimit rtprio=99 --ulimit memlock=-1 --shm-size=1g ...
```

| 參數 | 用途 |
|---|---|
| `--cap-add SYS_NICE --ulimit rtprio=99` | SCHED_FIFO 與負的 nice 值（`bench_group_rt` 的 G3–G7、`bench_cpu_burst` 的控制迴路） |
| `--ulimit memlock=-1` | `lock_memory`（`mlockall`，G5） |
| `--shm-size=1g` | `link: shm` 傳送數 MB 訊息時的環。8 MB 的訊息占 16–24 MB；接收端落後時超過 Docker 預設的 64 MB，訊息會遺失 |

## 執行

```bash
cd fw
python3 bench/run_bench.py --build <建置資料夾> --profile quick -o bench_report.json
```

| 選項 | 說明 |
|---|---|
| `--profile quick` | 約 10 分鐘。修改前後各跑一次，用於比較 |
| `--profile standard` | 約 1 小時。發行前或建立基準時使用 |
| `--profile soak --soak-hours H` | 長時間執行（1–24 小時），只執行記憶體洩漏測試 |
| `--suite <名稱>` | 只執行指定的測試，可重複指定。`--list` 列出所有名稱 |
| `-o <檔案>` | 報告的輸出位置 |

每次執行都先跑 `calibrate`：以已知的事件檢查量測工具本身（見[校準](#校準)）。校準失敗時報告標記 `calibration.ok: false`，`run_bench.py` 以結束碼 2 結束。

| 名稱 | 程式 | 量測對象 |
|---|---|---|
| `calibrate` | `bench_calibrate` | 主機的喚醒延遲、量測工具的誤差 |
| `group_rt` | `bench_group_rt` | 控制迴路 group 的啟動延遲與優先權設定的效果 |
| `intrabox` | `bench_intrabox` | 框內連線的延遲：串接、扇出、`ON_SYNC`、呼叫連線、資源、背壓 |
| `crossbox` | `bench_crossbox` | 跨框連線：`link: shm`、`link: ros` 與原生 `rclcpp` 的延遲、記憶體與 CPU |
| `memory_audit` | `bench_memory_audit` | 零複製、重複的資源宣告、COW 保留、tap 佇列的記憶體上界、每個 block 的記憶體 |
| `memory_soak` | `bench_memory_soak` | 長時間執行下的記憶體洩漏（只在 `soak` 執行） |
| `cpu_preload` | `bench_cpu_preload` | 啟動各階段的成本 |
| `cpu_sustained` | `bench_cpu_sustained` | 閒置成本、每則訊息的框架成本、tap 的成本 |
| `codec` | `bench_codec` | 每種訊息寫成 CDR 與讀回的成本，以 RMW 自己的序列化為對照 |
| `cpu_burst` | `bench_cpu_burst` | 框架偶發的 CPU 尖峰，以及它們對 1 kHz 控制迴路的影響 |

每個程式也可以單獨執行（例如 `build/bench_group_rt --profile quick --cases G0,G4`），各自的選項列在原始檔開頭的說明中。設定環境變數 `FW_BENCH_JSON=<檔案>` 時，結果寫入該檔；否則印在標準輸出以 `BENCH_JSON ` 開頭的一行。

### 比較兩次結果

```bash
python3 bench/compare_bench.py before.json after.json [--threshold 10] [--only REGEX] [--fail-on-regression]
```

`compare_bench.py` 先比較兩份報告的機器指紋：CPU、核心、PREEMPT_RT、建置類型或容器不同時，會指出比較的價值有限。接著逐一比較數值：名稱表示越小越好的指標（`…_ns`、`…_kb`、`cpu…`、`overruns`、`skipped`、`minflt` 等）增加超過門檻（預設 10%）即為退化；每秒處理的訊息數（`msgs_per_s`）則是減少超過門檻才算。低於雜訊下限的值（`…_ns` 1 µs、`…_kb` 64 kB）不判定。`--fail-on-regression` 在有退化時以結束碼 1 結束，可用於 CI。

## 報告的結構

```text
{
  "schema": "fw-bench-report/1",
  "profile": "standard",
  "env": { cpu_model, cpu_count, kernel, preempt_rt, container, cap_sys_nice, build_type, fw_commit, ... },
  "calibration": { "ok": true, "why": null },
  "benches": [
    { "name": "group_rt", "program": "bench_group_rt", "exit_code": 0, "wall_s": ..., "stdout": "...",
      "result": { "notes": [...], "cases": [ { "name": "G4_1000hz", "metrics": {...} },
                                              { "name": "G5_1000hz", "skipped": "原因" } ] } }
  ]
}
```

- `env`：機器的指紋。判讀前先看 `container`、`preempt_rt`、`cap_sys_nice`：在容器或未打 PREEMPT_RT 的核心上，尾端延遲主要反映主機。
- `notes`：程式對該次執行的提醒，例如 `/dev/shm` 太小、沒有 SCHED_FIFO 權限。
- `skipped`：該案例沒有執行，並說明原因。不是失敗。
- `stdout`：與 `metrics` 相同內容的簡短文字版，方便直接閱讀。

延遲一律以奈秒（`_ns`）記錄，並附 `p50`、`p95`、`p99`、`p99_9`、`p99_99`、`max` 與 `count`。百分位數的精度約為 1.5%。`p99_99` 需要至少一萬筆樣本才有意義；`quick` 的案例通常只有數千筆，此時應以 `max` 理解尾端。

## 判讀

### 校準

| 案例 | 內容 | 判讀 |
|---|---|---|
| `os_baseline` | 一條只做 `clock_nanosleep` 的 1 kHz 迴路 | 這台主機給任何執行緒的喚醒延遲。fw 的 group 不可能比它更準時，是所有即時性數字的下限 |
| `inject_2ms` | 每 500 個週期注入 2.0 ms 的工作 | 量得的最大週期時間與 2.0 ms 的誤差須小於 5% |
| `burst` | 名為 `fw:calib` 的執行緒在已知時刻耗用 5 ms CPU | Burst 偵測器須在該時刻指出該執行緒 |

`os_baseline` 的 `p50` 若已達數百 µs（Docker Desktop on macOS 常見），表示主機的計時器解析度或虛擬化層佔去了大部分延遲；此時 group 的數字只能用於同一台主機上的前後比較。

### 即時性：`group_rt`

案例名稱為 `G<n>_<頻率>hz`，`G0`–`G7` 是優先權設定的矩陣（G0 為 OS 基線，G1–G2 為預設排程，G3 為 `nice`，G4 為 `rt_priority`，G5 再加上 CPU 綁定與 `lock_memory`，G6 為兩個 group 與一般 block 共用的資源，G7 為同一顆 CPU 上的一般執行緒不停地送資料給 group 的成員）。

| 指標 | 意義 |
|---|---|
| `start_delay` | 每個週期比排程晚多少開始。與 [`GroupStats`](../concepts/control-loop.md#抖動與超時) 的 `start_delay` 定義相同 |
| `chain_latency` | 同一週期內從 device 讀取到寫回的時間 |
| `inter_cycle_gap` | 兩個週期開始的間隔；`max` 即最長的間隔 |
| `fw_stats` | 框自身的 `GroupStats`：`late_starts`、`overruns`、`skipped`，用於對照 |
| `minflt`、`majflt` | group 執行緒在量測期間的分頁錯誤。G5（`lock_memory`）之後應接近 0 |

判讀時先比較 G4 與 G0：兩者 `start_delay` 的 `p99` 相近，表示框架沒有在主機之上增加可觀的延遲。G2 與 G4 的差距是 `rt_priority` 在負載下的效果。G6 與 G7 看 group 要等一般執行緒時會等多久：`fw_stats` 的 `cycle_time` 最大值應接近那個一般 block 持有資源的時間（G6，300 µs）與 G4 的值（G7），`overruns` 應為 0。group 錯過的週期不會補做（`skipped`）；主機的喚醒延遲接近一個週期時，迴路的實際頻率會降為一半，這時 `skipped` 約等於 `cycles`。

### 框內與跨框的延遲：`intrabox`、`crossbox`

`intrabox` 的 `baseline` 是同樣的串接以一般函式呼叫完成的時間，即不經排程的下限。其餘案例的 `latency` 減去它，就是框架的排程成本。`wait` 是框的 `PortStats` 中「可執行到處理函式開始」的等待，表示 worker 是否足夠。`loss_ratio` 只在背壓案例預期大於 0。

`crossbox` 每個案例分別以 `shm`、`ros`、`rclcpp` 三種傳輸執行；`rclcpp` 是同樣訊息的原生 ROS 2 對照。

| 指標 | 意義 |
|---|---|
| `latency` | 單向延遲（兩端使用同一個 `CLOCK_MONOTONIC`） |
| `loss_ratio` | 量測期間遺失的比例。`link: shm` 遺失時先檢查 `/dev/shm` 的大小（報告的 `notes`） |
| `memory_kb`、`memory_amplification_<傳輸>` | 各行程 PSS 的總和；與同傳輸 64 B 案例相比，每則訊息在記憶體中保留了幾份 |
| `shm_kb_highest`、`shm_files_highest`、`shm_files_at_end` | `/dev/shm/fw.*` 的用量。`varsize` 案例的結束值應不高於最高值：環變大後，舊的區段要被釋放 |
| `sender_cpu_us_per_msg`、`receiver_cpu_us_per_msg` | 發送與接收行程每則訊息的 CPU 時間 |
| `reconnect_ms` | `restart_*`：被終止的行程重新啟動到收到第一則訊息的時間，含行程啟動、ROS 初始化、configure/activate 與 discovery |

### 記憶體：`memory_audit`、`memory_soak`

`memory_audit` 的資料一律是非零且隨機的內容，以免 Linux 以零頁對應而讓 RSS 與 PSS 失真；每個案例都檢查一個影格的記憶體至少等於它的大小（`frame_resident`）。

| 案例 | 預期 |
|---|---|
| `fanout_<負載>_<n>` | `zero_copy: true`：1、4、8 個消費者的記憶體差距小於半個影格，即扇出不複製資料 |
| `resources_shared` 與 `resources_separate` | 前者約為一份資源的記憶體，後者約四份 |
| `versioned_slow_reader` | `retained_tiles_max`：慢讀取者持有的版本使多少 tile 無法釋放 |
| `tap_queue_<n>` | `bounded: true`：tap 佇列的記憶體不超過 `tap_queue + 6` 個影格 |
| `blocks_<n>` | 沒有預期值，用於前後比較。`block_heap_bytes` 是一個 block 在 heap 上的位元組，`block_bytes` 是行程增加的記憶體除以 block 數，含執行緒與配置器，所以 block 少時較大 |

`memory_soak` 每秒取樣一次，先取每 10 秒的最低值（排除正在傳遞中的影格），再以線性回歸求出每小時的斜率與 R²。判定洩漏的依據是 heap 的使用量（`heap`）與 heap 以外的記憶體（`outside_heap`），PSS 只供參考：glibc 會把釋放的大區塊留在 arena 中以便重用，PSS 因此先上升後持平，而 heap 的使用量不變。

| 指標 | 意義 |
|---|---|
| `verdict.leak` | 是否判定為洩漏 |
| `verdict.<序列>.slope_mb_per_h`、`r2` | 各序列（`heap`、`outside_heap`、`pss`、`rss`、`private_dirty`）每小時的增長與線性程度。`heap` 或 `outside_heap` 的斜率高於 10 MB/h、R² 高於 0.6，且分析期間共增長 2 MB 以上，才判定為洩漏 |
| `verdict.threads_grew`、`verdict.fds_grew` | 執行緒或檔案描述子在結束時比暖機後多，也判定為洩漏 |
| `series` | 每 `--series-every` 秒一筆的取樣，可自行繪圖 |
| `calibration_ok` | 執行前的自檢：注入每 100 影格 1 MB 的洩漏須被判為洩漏，未注入時不得誤判 |

可偵測的洩漏速率取決於執行時間：45 秒內，無洩漏的執行其斜率仍會在數百 MB/h 的範圍內浮動，自檢注入的洩漏約 4 GB/h（四個持有者各每 100 影格 1 MB）；一小時約可看出 10 MB/h。要確認較慢的洩漏，需要更長的 soak。

### CPU：`cpu_preload`、`cpu_sustained`、`codec`

`cpu_preload` 的每次啟動都在獨立的行程中進行，各階段（`load`、`parse_flat`、`parse_sub`、`validate`、`configure`、`ttff`、`par_first`、`par_second`）分別記錄時間、CPU、分頁錯誤與新增的執行緒，取中位數與最大值。`par_first` 與 `par_second` 的差是 `THREADS(n)` 執行緒池延後建立的成本。

`cpu_sustained` 的處理函式不做任何事，量得的就是框架本身的 CPU：

| 案例 | 判讀 |
|---|---|
| `idle_<n>blocks_<b>boxes` | 沒有資料流動時每秒耗用的 CPU（`cpu_ms_per_s`）與每秒的 context switch（`switches_per_s`） |
| `tax_<頻率>hz` 與 `bare_<頻率>hz` | 每則訊息經過 5 跳的 CPU（`cpu_us_per_msg`）與 heap 配置次數（`allocs_per_msg`），以及實際達到的頻率；`bare_` 是相同節奏下的純函式呼叫。實際頻率低於目標時，表示已達這台機器的飽和點 |
| `full_<n>workers` 與 `full_<n>workers_rt` | 四個來源不停地送，各經過 5 個 block，框最多每秒完成幾則（`msgs_per_s`），以及每則的配置次數。`_rt` 的框內多一個有 `rt_priority` 的 group；兩者應相近，差距大表示 group 的優先權設定拖慢了其他 block |
| `tap_<負載>_<方式>` | tap 的成本：`off`（未 tap）、`publish`、`record`（`TapRecorder`，與 `fw_container` 錄製時相同）與 `mcap_none`／`mcap_lz4`／`mcap_zstd`。看 `fw:tap` 執行緒的 CPU 與 `dropped`：`fw:tap` 接近 1000 ms/s 表示寫入跟不上資料 |

`codec` 的每個案例是一種訊息：

| 指標 | 意義 |
|---|---|
| `to_1000_ns`、`from_1000_ns` | 寫成 CDR 與讀回一千則的時間。以一千則計，是因為小訊息一則只需數奈秒，低於比較的雜訊下限 |
| `to_allocs`、`from_allocs` | 每則的 heap 配置次數 |
| `rmw_to_…`、`rmw_from_…` | 同一則訊息以 `rclcpp::Serialization` 處理的數字，作為對照 |
| `copy_1000_ns` | 只複製同樣多的位元組所需的時間：任何序列化的下限。數百 KB 以上的訊息應接近它 |

### 偶發的 CPU 尖峰：`cpu_burst`

每個情境的框內都有一條 1 kHz 的 group 控制迴路（可用時為 SCHED_FIFO 80），同時由 Burst 偵測器以 5 ms 的視窗觀察所有 `fw:*` 執行緒：一個執行緒在一個視窗內的 CPU 超過 1 ms 與「平均值加五個標準差」兩者中的較大值，即記為一次 burst。

| 情境 | 誘發的事件 |
|---|---|
| `B0` | 只有迴路，作為基線 |
| `B1` | 100 個多處理函式的 block 與一個 versioned `TiledMap`：計時器每個統計視窗整理一次 |
| `B2` | 30 Hz、6.2 MB 輸出的 tap 錄製 |
| `B4` | 50,000 個 tile 的 COW 資源，慢讀取者每 2 秒放開一次舊版本 |
| `B5` | `THREADS(8)` 首次 `parallel_for`，以及等待同一資源的六個 block |
| `B6` | 4 條 1 kHz 的串接，第五個來源中途結束（EOS） |
| `B7` | 每 250 ms 改寫一次 `config://` 參數檔 |
| `B9` | 每秒 200 次配置並寫入 8 MB |

| 指標 | 意義 |
|---|---|
| `bursts_by_thread` | 依執行緒角色（`fw:worker`、`fw:timer`、`fw:watch`、`fw:tap`、`fw:grp-<g>` 等）分類的次數與單一視窗的最高 CPU |
| `largest_bursts` | 最大的五次 burst：時刻、執行緒、CPU、當時的分頁錯誤 |
| `rt_gap`、`rt_chain` | 迴路兩個週期的間隔與鏈延遲 |
| `rt_late_cycles`、`rt_skipped_periods` | 間隔超過 1.5 個週期的次數，以及 group 跳過的週期數 |
| `perf_top` | 以 `--perf` 執行且安裝了 `perf` 時，該情境最耗 CPU 的符號 |

判讀時，把各情境與 `B0` 比較：burst 的執行緒指出成本的來源；迴路的 `rt_gap` 與 `rt_skipped_periods` 在 burst 發生時是否變差，說明這個來源是否影響控制迴路。若 `B0` 本身已跳過 5% 以上的週期，報告會在 `notes` 註記：這台主機的喚醒延遲已接近一個週期，各情境的迴路數字主要反映主機。

## 常見的失真來源

| 現象 | 原因與處理 |
|---|---|
| 所有尾端延遲都在數百 µs 以上 | 虛擬化或未打 PREEMPT_RT 的核心。看 `calibrate` 的 `os_baseline`；正式的即時性結論需在實體機上量測 |
| G3–G7 全為 `skipped` | 容器沒有 `SYS_NICE`、`rtprio` 或 `memlock` 的權限 |
| `link: shm` 的大訊息遺失 | `/dev/shm` 太小，見[前提](#前提) |
| 兩次 `quick` 的結果差距很大 | 主機的其他負載、CPU 的頻率調整。以 `standard` 或多跑幾次再比較 |
| 只做數十 µs 工作的執行緒（例如 `fw:grp-<g>`）出現數 ms 的 burst，或單一視窗的 CPU 超過視窗長度 | 虛擬機中，主機搶走 vCPU 的時間會計入客體執行緒的 CPU（steal），Burst 偵測器無法區分。以實體機確認 |
| 記憶體數字接近 0 | 測試資料是零或常數；fw 的測試已避免，自行撰寫的測試也應避免 |
