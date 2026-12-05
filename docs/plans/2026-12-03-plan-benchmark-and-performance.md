# 設計與分期計畫：效能基準測試與執行期定量評估（Benchmark Suite）

> 狀態：2026-12-03 設計草案。**實作進度（2026-12-05）**：Phase 0 已完成——框架執行緒命名（`fw:worker-N`、`fw:par-N`、`fw:grp-<g>`、`fw:drv-<b>`、`fw:timer`、`fw:tap`、`fw:watch`、`fw:shm-rx`、`fw:agent`、`fw:stream`，`fw/src/threads.cpp` `set_thread_name`）、`fw/bench/bench_common.hpp`（HDR 式延遲直方圖 p50–p99.99、`/proc` PSS/RSS/Private_Dirty/`/dev/shm`、執行緒微視窗 Burst 偵測器、JSON 報告）、`fw/bench/bench_calibrate.cpp`（§6.1 量測自檢：OS 基線、2.0 ms 注入、Burst 歸因）、`fw/bench/run_bench.py`（環境指紋、Release 檢查、`quick/standard/soak`）與 `fw/bench/compare_bench.py`；單元測試 `tests/test_bench_common.cpp`。Phase 1 已完成——`fw/bench/bench_group_rt.cpp`（Suite 1A：100/500/1000 Hz、G0–G6 矩陣；`start_delay` 以 `Container::next_due()` 取得排程相位，與框架 `GroupStats` 的平均值與最大值一致；缺少權限的組別標記 `skipped` 並附原因）、`fw/bench/bench_intrabox.cpp`（Suite 1B：純 C++ 對照、1/5/10 跳鏈、1→4/1→8 扇出、2/4 輸入 `ON_SYNC` exact/slop、`CALLS` `MAX_INFLIGHT` 1/4、`writer_pref`/`versioned` 資源競爭、worker 配比、`drop_oldest`/`drop_newest` 背壓）、`fw/bench/bench_crossbox.cpp`（Suite 1C：`shm`／`ros`／原生 `rclcpp`，64 B–12 MB、1→4、三框串接、1 MB↔8 MB 變動大小、接收端／發送端 SIGKILL 重啟與 `/dev/shm` 殘留檢查）；`run_bench.py` 註明容器所需權限（`--cap-add SYS_NICE --ulimit rtprio=99 --ulimit memlock=-1 --shm-size=1g`）。首輪觀察：`SYNC_SLOP` 近似配對約多等一個週期才決定一組；Docker 預設 64 MB `/dev/shm` 容不下 8 MB 訊息的環（約 70 MB），`bench_crossbox` 會於報告註記。Phase 2 已完成——`fw/bench/bench_memory_audit.cpp`（Suite 2A：高熵非零資料；1080p 影格、128 線點雲（60%–120% 浮動）、`fw::Image` 1080p/4K 的 1→1/4/8 扇出零複製驗證；共用 vs 各自宣告 16 MB 資源；`versioned` `TiledMap` 慢讀取者的 `retained_tiles`；`tap_queue` 8/32 記憶體上界；每個案例於獨立 fork 行程執行以免 allocator arena 殘留干擾）、`bench_crossbox` 增加各行程 PSS、`/dev/shm` 取樣與各傳輸的記憶體放大係數、`fw/bench/bench_memory_soak.cpp`（Suite 2B：影像扇出＋COW 慢讀取＋tap＋1 kHz 鏈，週期性 deactivate/activate 與 box 重建；每秒取樣 RSS/PSS/Private_Dirty/mallinfo2/fds/執行緒/`/dev/shm`；以每 10 秒下包絡的線性回歸斜率與 R² 判定洩漏，判定依據為 heap 使用量與 heap 以外的記憶體，並含 fork 子行程的注入洩漏自檢）。首輪觀察：框內扇出四種負載皆為零複製（每多一個消費者 0.00 影格）；`link: shm` 傳 6.2 MB 訊息時兩行程 PSS 合計約為訊息的 11–17 倍（`ros` 約 6–8 倍、原生 `rclcpp` 約 4–9 倍；單次 PSS 快照，各次之間有波動），`shm` 的額外部分主要來自 8 槽的環；釋放後的大影格留在 glibc arena 中，PSS 先升後持平而 heap 使用量不變，故不以 PSS 單獨判定洩漏。Phase 3 已完成——`fw/bench/bench_cpu_preload.cpp`（Suite 3A：每次啟動於獨立 fork 行程；載入 1/10/50 個區塊的動態庫、200 區塊平面圖與 20 個子圖實例的解析、`validate`、`configure`、首筆輸出（TTFF）、首次與第二次 `parallel_for`，取中位數與最大值）、`fw/bench/bench_cpu_sustained.cpp`（Suite 3B：10/50/200 區塊、1/4 框的 Idle 基線與 agent 連線；100 Hz–50 kHz 五跳鏈的每訊息框架稅與配置次數，附純 C++ 對照；小訊息、1 kHz 控制量與 30 Hz 1080p 影像的 tap 成本，分 publish、`TapRecorder`、mcap 無壓縮／lz4／zstd）、`fw/bench/bench_cpu_burst.cpp`（Suite 4：每個情境的框內皆有 1 kHz 群組控制迴路（可用時為 SCHED_FIFO 80），同時以 5 ms 微視窗 Burst 偵測器觀察；B0 基線、B1 計時器統計、B2 tap 錄製、B4 COW 釋放風暴、B5 執行緒池首用與資源等待替身、B6 EOS、B7 `config://` 重新載入、B9 配置器風暴；記錄 Burst 依執行緒分類、最大事件、迴路間隔與鏈延遲、框架自身 `GroupStats` 的跳過週期數；`--perf` 以 `perf record` 取得各情境的熱點符號。B3 由 `bench_crossbox` 的變動大小案例涵蓋，B8 需行為樹專案，皆於報告標記 `skipped` 並附原因）；`bench_crossbox` 增加發送端與接收端每訊息 CPU。首輪觀察：冷啟動各階段皆在數毫秒內；五跳鏈約 35k msg/s 飽和，每訊息約 29 µs CPU、37–39 次配置（純 C++ 0.18 µs）；Idle 成本 0.7–2.6 ms/s；30 Hz 1080p 影像以 `TapRecorder`（zstd）錄製約 360 ms/s，mcap lz4 預設層級約 1.05 s/s 且跟不上（90 筆中僅寫入 28 筆）；Burst 歸因：B1 為 `fw:timer`（單一視窗最高約 7 ms）、B4 與 B5 為 `fw:worker`、B7 為 `fw:watch`（解析設定檔，最高約 5 ms）；群組迴路於週期截止時間已過時跳過該週期而不追趕，Docker Desktop 喚醒延遲接近一個週期時，迴路實際頻率降為一半（B0 亦然，`bench_cpu_burst` 會於報告註記），因此本機上各情境的迴路間隔主要反映主機而非框架。Phase 4 已完成——基線報告 `docs/benchmarks/baseline-2026-12-05.md`（原始資料 `baseline-2026-12-05/standard.json` 與 `soak.json`），含各 Suite 結果、量測限制與 Top 9 瓶頸清單；判讀指南 `fw/docs/reference/benchmarks.md`（中英文）。1 小時 soak：校準與注入洩漏的自我檢查皆通過，heap −0.1 MB/h、heap 以外 +3.8 MB/h（R² 0.15）、執行緒與檔案描述元不變，無洩漏。量測工具的修正：`bench_calibrate` 的 burst 執行緒於量測停止後才結束（否則最後一個視窗不會被取樣）；`bench_memory_soak` 的自我檢查改以 3 秒為底並要求整段增加超過 5 MB（短跑的點數太少時曾誤判）。
>
> **核心原則：先量測、再優化（Measure First, Optimize Second）**。
> 現有測試（`fw/tests/`）著重於功能正確性與回歸除錯，既有 `fw/bench/`（`bench_hot`、`bench_fusion`、`bench_send`、`bench_tap`）則僅針對個別歷史審查項目（E7–E10）做點狀量測。本計畫旨在建立一套**系統化、可重現、含對照組**的基準測試套件，定量回答三個決定框架能否承載正式機器人系統的核心問題：
> 1. **穩定性與即時性**：`group` 即時排程／抖動／延遲／優先權調配、框內連線與框外連線（`shm` / `ros`）的長尾延遲與穩定性。
> 2. **記憶體佔用量與洩漏**：真實大容量訊息（真實高解析度影像、動態點雲、大型共享資源）在長時間與多消費者情境下的 RSS/PSS/SHM 佔用、重複宣告／複製檢查與洩漏趨勢。
> 3. **CPU 佔用率拆解（重點：不定期 Burst）**：將框架本身的 CPU 負擔拆分為 **一次性 Preload**、**持續性消耗**、與即時系統最致命也最難捕捉的 **不定期 Burst**，並建立事件歸因機制。

---

## 0. 現況盤點與評估架構總覽

### 0.1 現有基礎與缺口

| 現有元件 | 已有能力 | 目前缺口 |
|---|---|---|
| `fw/bench/bench_hot.cpp` | 單框 heap allocs/call、EOS 吞吐、純核心 `idle` CPU | 未涵蓋 `fw_container` + `fw_ros` + `fw_agent`、無延遲分位數與長尾分布 |
| `fw/bench/bench_tap.cpp` | `tap` 的 `off / publish / stream` 平均 CPU（4 秒） | 僅用空 `tap_sink`，未測真實 `TapRecorder`（MCAP 壓縮與寫檔 burst） |
| `fw/bench/bench_send.cpp` | `encode_envelope` 與 `pub->publish` 單點耗時 | 未測跨行程真實 `shm` vs `ros` 雙向對照與長期穩定性 |
| `fw/src/stats.hpp` | 無鎖 log `Histogram`（輸出 `mean`、`p95`、`max`，誤差約 12%） | 缺少即時系統關鍵的 `p50 / p99 / p99.9 / p99.99`、無時間序列與 burst 快照 |
| 框架內部執行緒 | `worker`、`group`、`timer`、`tap`、`shm-rx`、`watch` | 尚未設定 OS 執行緒名稱（`pthread_setname_np`），難以在 `perf` / `/proc` 中精準歸因是哪條框架執行緒引發 CPU burst |

### 0.2 基準測試系統架構

```mermaid
flowchart TD
    subgraph Prep["前置可觀測性準備 (零優化、零熱路徑負擔)"]
        TNAME["執行緒命名 (pthread_setname_np)<br/>fw:worker / fw:grp / fw:timer / fw:tap / fw:shm"]
        HDR["高解析度延遲收集器 (HDR Histogram)<br/>p50 / p95 / p99 / p99.9 / p99.99 / max"]
        PROBE["外部探針 (Linux /proc, getrusage, perf/schedstat)<br/>PSS, Private_Dirty, /dev/shm, 執行緒微視窗 CPU"]
    end

    subgraph Suites["四大基準測試套件 (Release Build)"]
        S1["Suite 1: 穩定性與即時性<br/>1A Group RT與優先權 | 1B 框內連線 | 1C 框外 shm vs ros"]
        S2["Suite 2: 記憶體與長時 Soak<br/>2A 真實影像/點雲零複製與重複佔用 | 2B 長時洩漏回歸"]
        S3["Suite 3: CPU 負擔拆解<br/>3A 一次性 Preload | 3B 持續性框架稅 | 3C 裸機/rclcpp 對照"]
        S4["Suite 4: 不定期 CPU Burst 獵捕 (重點)<br/>微視窗監測 + 9 大框架高風險源主動誘發 + Call-stack 歸因"]
    end

    subgraph Report["統一產出與回歸比較"]
        JSON["bench_report.json<br/>(環境指紋 + 分位數 + 事件時間軸)"]
        CMP["compare_bench.py<br/>(前後版本差異報表與門檻檢查)"]
    end

    TNAME --> S1
    TNAME --> S4
    HDR --> S1
    HDR --> S4
    PROBE --> S2
    PROBE --> S3
    PROBE --> S4

    S1 --> JSON
    S2 --> JSON
    S3 --> JSON
    S4 --> JSON
    JSON --> CMP
```

---

## 1. 測試環境契約與對照組（避免失真數據）

所有 benchmark 透過統一入口 `fw/bench/run_bench.py` 執行，並強制遵守以下可重現規則：

1. **強制 Release 建置檢查**：偵測到 Debug / 未最佳化建置時直接警告或拒絕產出正式報告。
2. **環境指紋自動記錄（Environment Fingerprint）**：每份 `bench_report.json` 自動寫入 CPU 型號、核心數、CPU frequency governor（`performance` / `powersave`）、Linux kernel 版本（是否 `PREEMPT_RT`）、`isolcpus` / `nohz_full` 設定、總記憶體、編譯器與 glibc 版本、ROS distro、`fw` git commit 與 ABI 版本、是否於容器內執行及 `CAP_SYS_NICE` / `memlock` 權限。
3. **內建對照組（Baselines）**：用來切分「作業系統本身抖動」vs「ROS/DDS 成本」vs「`fw` 框架負擔」：
   - **OS 排程基線**：同等頻率下以 `clock_nanosleep(TIMER_ABSTIME)` 實作的極簡 `cyclictest`-style 參考迴圈，量化主機本身的喚醒抖動下限。
   - **框內對照**：裸 C++ 直接函式呼叫鏈 vs `fw` `Container` 排程。
   - **框外對照**：原生 `rclcpp` 跨行程 pub/sub vs `fw` `link: ros`（DDS）vs `fw` `link: shm`（共享記憶體環）。
4. **執行檔級（Profiles）**：
   - `quick`（約 3–5 分鐘）：日常開發與改動前後快速評估。
   - `standard`（約 20–30 分鐘）：發版前完整基線建立（含高壓力噪音與全項 Burst 誘發）。
   - `soak`（1–24 小時，可設定）：長時記憶體洩漏斜率與罕見長尾 burst 獵捕。

---

## 2. 支柱一：穩定性、即時性、延遲與抖動（Suite 1）

### 2.1 Suite 1A：Control-Loop `group` 即時性與優先權調配矩陣

評估 `fw/src/container_groups.cpp`（`group_loop`）與 `fw/src/priority.cpp`（`nice`、`SCHED_FIFO`、`cpus`、`mlockall`）在真實競爭負載下的表現。

- **測試頻率**：`100 Hz`（10 ms）、`500 Hz`（2 ms）、`1000 Hz`（1 ms），單次至少採集 `100,000` 個週期（確保 `p99.99` 具統計意義）。
- **控制迴圈拓撲**：模擬真實控制鏈 `Device(ON_READ) → Algorithm(PID) → Actuator(ON + SAFE_STOP) → Device(write)`，外加背景高頻雜訊（背景 box 跑影像處理、worker pool 滿載、以及外部 `stress-ng` CPU/VM/IO 壓力）。
- **優先權調配對照矩陣**：

| 組別 | 排程與優先權設定 | 噪音負載 | 驗證目的 |
|---|---|---|---|
| G0 | `cyclictest` OS 基線（同頻率、同權限） | 有噪音 | 建立作業系統抖動物理下限 |
| G1 | 預設排程（`SCHED_OTHER`） | 無噪音 | 無干擾下的框架排程基線 |
| G2 | 預設排程（`SCHED_OTHER`） | 有噪音（同行程＋系統雜訊） | 觀察未調配優先權時的抖動惡化幅度 |
| G3 | `priority: { nice: -10 }` | 有噪音 | 評估一般非 RT 優先權的改善程度 |
| G4 | `group: { rt_priority: 80 }`（`SCHED_FIFO`） | 有噪音 | 驗證 RT 排程對搶佔延遲的抑制效果 |
| G5 | `rt_priority: 80` + `cpu: <isolated>` + `lock_memory: true`（`mlockall`） | 有噪音 | 驗證最佳化 RT 配置下的最壞延遲與零 page fault |
| G6 | 雙 group 競爭（`1 kHz rt=85` vs `100 Hz rt=70`）+ 共享資源 | 有噪音 | 驗證多 group 並存與**優先權反轉（Priority Inversion）**影響（當低優先權非 group block 持有共享資源鎖時，量測高優先權 group 的最壞阻塞時間） |

- **量測指標**：
  - `start_delay`（喚醒抖動）：`p50 / p95 / p99 / p99.9 / p99.99 / max`、`late_starts`、`skipped`
  - `cycle_time`（整串執行時間）：`p50 / p95 / p99 / p99.9 / p99.99 / max`、`overruns`
  - `inter_cycle_gap`（相鄰週期實際間隔）：`min / p50 / p99 / max`（`longest_gap`）
  - `minflt` / `majflt`（驗證 `lock_memory: true` 是否徹底消除執行期 page fault）

### 2.2 Suite 1B：框內連線（Intra-Box）穩定性、延遲與抖動

評估 `Container` worker pool 排程在不同圖拓撲與負載下的延遲與穩定性：
- **拓撲矩陣**：
  1. 單跳（1-hop）與深鏈（5-hop、10-hop）
  2. 扇出（`1 → 4`、`1 → 8`）
  3. 雙輸入／四輸入 `ON_SYNC`（`exact` 與 `slop` 模式）
  4. `CALLS` / `SERVES` 請求回應往返（不同 `MAX_INFLIGHT`）
  5. 共享資源競爭（`writer_pref` vs `versioned` COW，多讀一寫）
  6. 執行緒配比影響：`workers` 小於／等於／大於活躍鏈數與實體核心數
  7. 背壓與佇列策略：`QUEUE(drop_oldest)` vs `QUEUE(drop_newest)` 在超載（2× 消費能力）下的延遲穩定性與不鎖死驗證
- **量測指標**：端對端延遲（`p50 / p95 / p99 / p99.9 / max`）、到達間隔抖動（inter-arrival jitter）、丟包率、佇列深度分布。

### 2.3 Suite 1C：框外連線（Cross-Box）穩定性：`link: shm` vs `link: ros`（DDS）

兩個以上獨立 `fw_container` 行程在同機通訊（於 payload 內嵌 `CLOCK_MONOTONIC` 發送時間戳，同機跨行程無時鐘偏移，可精確量測單向延遲）：
- **訊息大小矩陣**：
  - `64 B`（IMU / 控制命令 @ 1000 Hz）
  - `4 KB`（Odometry / JointState @ 200 Hz）
  - `256 KB`（LaserScan / 壓縮影像 @ 30 Hz）
  - `6.2 MB`（1920×1080 BGR8 `fw::Image` @ 30 Hz）
  - `12 MB`（4K 影像或高密 `PointCloud2` @ 10 Hz）
- **拓撲與異常穩定性**：
  1. `1 → 1` 與 `1 → 4` 跨框多訂閱者（比較 `shm` vs `ros` vs 原生 `rclcpp`）
  2. 三框串接（`box_a → box_b → box_c`）累積延遲與抖動
  3. 變動大小訊息（點雲 1 MB ↔ 8 MB 波動，觀察 `shm_ring.cpp` `Writer::grow()` 造成的長尾尖刺）
  4. 韌性穩定性：長時間傳輸中反覆 crash／restart 接收端或發送端 box，量測重連恢復時間、是否漏訊、以及 `/dev/shm/fw.*` 是否完全清理。
- **量測指標**：單向跨行程延遲（`p50 / p95 / p99 / p99.9 / max`）、抖動、有效吞吐（MB/s）、掉訊率、重連時間。

---

## 3. 支柱二：記憶體佔用量、重複佔用與長時洩漏（Suite 2）

### 3.1 真實大容量測試資料（防範 Linux Zero-Page 失真）

> [!IMPORTANT]
> **關鍵量測細節**：若用 `std::vector<uint8_t>(6_MB, 0)` 或固定常數填充測試緩衝區，Linux 核心會透過 zero-page mapping 或未觸發 COW 造成 `RSS`/`PSS` 被嚴重低估。本套件強制使用**真實非零像素影像與真實結構點雲資料**：
> - **真實影像（`fw::Image` / `sensor_msgs/Image`）**：內建可重現的合成高熵真實紋理影像／真實 PNG 樣本解碼為 `cv::Mat`（`1920×1080 BGR8 ≈ 6.2 MB`、`3840×2160 BGR8 ≈ 24.9 MB`），每幀寫入時間戳與真實像素擾動確保實體分頁真正配置。
> - **真實光達點雲（`fw::PointCloud2`）**：模擬 64 線（`131,072 pts × 32 B ≈ 4.2 MB @ 20 Hz`）與 128 線（`262,144 pts × 32 B ≈ 8.4 MB @ 10 Hz`），並支援**動態點數波動**（如 60%–120% 浮動）模擬實際環境遮擋。
> - **大型共享資源**：`fw::TiledMap`（10,000+ tiles，COW 版本更新）、`fw::OccupancyGrid`（4000×4000 ≈ 16 MB）。

### 3.2 Suite 2A：零複製、記憶體放大與重複資源宣告審計

以 Linux `/proc/<pid>/smaps_rollup` 的 **`PSS`（Proportional Set Size）** 搭配 `RSS`、`Private_Dirty`、`/dev/shm` 實際使用量做精準核算（避免多行程共享頁被 `RSS` 重複計算）：

1. **框內零複製驗證（`1 → 1`, `1 → 4`, `1 → 8` 扇出）**：
   - 傳遞 1080p / 4K `fw::Image` 與 128 線 `PointCloud2`，驗證下游多消費者接收時，記憶體增量是否為 `O(1)`（零複製），而非隨消費者數量倍增。
2. **跨框記憶體放大係數（Memory Amplification Factor）**：
   - 量測 `fw::Image` 與 `PointCloud2` 經 `link: shm` 與 `link: ros` 傳遞時的總系統記憶體（`sum(PSS)` + `/dev/shm`），對比 `image_to_ros()`、`encode_envelope()`（`fw/src/ros/image.cpp`、`bench_send.cpp`）與 SHM ring `depth × slot_bytes` 造成的瞬間峰值倍數。
   - 驗證 `shm_ring.cpp` `Writer::grow()` 切換新 segment 後，舊 segment 是否在所有 reader 切換後確實 `munmap` 並從 `/dev/shm` 釋放。
3. **重複資源宣告與多實例佔用檢查**：
   - **唯讀共享檔案／Plugin**：多個 block 透過 URI 讀取同一份大型檔案（`config://`、自訂 `ONE_INSTANCE` plugin）時，驗證僅佔用 1 份記憶體而非 N 份。
   - **同一型別資源重複宣告**：驗證同一 box 內宣告多個資源 vs 共享同一資源的記憶體差異，並檢查 `versioned` COW 資源在慢讀取者情境下的 `retained_tiles` / `retained_bytes` 實際記憶體占用與回收時機。
   - **`tap` 佇列記憶體上界**：在 1080p 30 Hz 影像開啟 `tap`（`record: true`、`publish: true`、`stream`）且人為降速磁碟寫入時，驗證總記憶體嚴格有界於 `O(tap_queue × frame_size)`，不會無限膨脹。

### 3.3 Suite 2B：長時 Soak Test 與洩漏趨勢分析

- **測試腳本**：同時運行真實 1080p 30 Hz 影像鏈 + 64 線動態點雲跨框傳輸 + `TiledMap` COW 持續寫入／快照 + `tap_record` 寫 MCAP + 週期性 `config://` 熱更新 + 反覆 `activate / deactivate`（100 輪）+ 週期性子 box 重啟（50 輪）。
- **取樣時間序列（每 1 秒）**：`VmRSS`、`PSS`、`Private_Dirty`、`mallinfo2().uordblks`（實際使用 heap vs 碎片）、開啟的檔案描述符數（`/proc/<pid>/fd`）、`/dev/shm/fw.*` 檔數與總大小、執行緒數。
- **洩漏判定模型**：
  - 扣除暖機期（例如前 60 秒）後，對 `PSS` 與 `Private_Dirty` 計算**線性回歸斜率（MB/hour）**與判定係數 $R^2$：區分「allocator 穩定平台期（plateau）」vs「單調上升洩漏」。
  - 支援 `--profile-mem` 選配模式，掛接 `LSan` / `heaptrack` 針對成長中的配置點產出分配來源報告。

---

## 4. 支柱三：CPU 佔用率剖析 — Preload / Sustained / Aperiodic Burst（Suite 3 & 4，重點！）

### 4.1 Suite 3A：一次性啟動與載入負擔（One-Shot Preload）

針對冷啟動與熱啟動，分段計時並量測 CPU time、wall time、major/minor page faults 與執行緒數：
1. **載入階段**：`dlopen` 載入 block 函式庫（1 個／10 個／50 個 block）。
2. **解析與驗證階段**：`parse_graph_file()`（含大型圖與 Sub-Graph 展開）+ `validate()`。
3. **`configure()` 階段**：ROS node 建立、DDS discovery、SHM ring `posix_fallocate` + `mmap`、`mlockall` 預鎖、初始 `config://` / `robot://` / `data://` 載入。
4. **`activate()` → 第一筆有效輸出（Time-to-First-Frame, TTFF）**。
5. **隱藏首次觸發成本**：專門量測 `fw::parallel_for` 第一次呼叫時 lazy 建立 `WorkerPool` 執行緒的成本（見 `fw/src/container_threads.cpp:23-28`），確認是否應於未來優化改為 `configure` 期預建。

### 4.2 Suite 3B：持續性框架消耗（Sustained Framework Tax）

使用「空白／固定工作量 handler」扣除演算法本身運算，純粹量測 `fw` 框架稅：
1. **完整 Idle 基線**：啟動完整 `fw_container`（含 `fw_ros` + `fw_agent`）於 10 / 50 / 200 個 block、1 / 4 個 box 下完全無資料流時的持續 CPU % 與每秒 context switch 次數。
2. **每訊息框架稅（μs CPU / msg 與 allocs / msg）**：分別在 `100 Hz`、`1 kHz`、`10 kHz`、`50 kHz` 下量測框內排程、`shm` 跨框、`ros` 跨框的持續 CPU 佔用，與裸 C++ / 原生 `rclcpp` 並列比較。
3. **觀測與錄製持續成本**：擴充 `bench_tap.cpp`，納入真實 `TapRecorder`（MCAP 寫檔，含無壓縮 / lz4 / zstd）與 `fw_agent` live stream 在 200 Hz 小封包、1 kHz 控制訊號、30 Hz 1080p 影像下的持續 CPU %。

### 4.3 Suite 4：不定期 CPU Burst 獵捕與歸因（重點設計）

> [!WARNING]
> **為何平均 CPU% 抓不到致命 Burst？**
> 在 1 kHz（1 ms 週期）控制系統中，只要每 5 秒出現一次 3 ms 的框架內部 CPU burst，就能直接造成 **300% 週期超時（overrun）**；但以 1 秒或 5 秒平均來看，該 burst 只貢獻 `0.06%` CPU，在 `top` / `pidstat 1` 中完全隱形。

本計畫透過**三層機制**專門獵捕並歸因不定期 Burst：

#### 機制一：執行緒級微視窗偵測器（Micro-Window Thread Burst Monitor）
- **前置補強**：為 `fw` 內部所有執行緒加上語意名稱（`fw:worker-N`、`fw:grp-<name>`、`fw:timer`、`fw:tap`、`fw:shm-rx`、`fw:watch`、`fw:ros-exec`）。
- **監測粒度**：
  - 在基準測試工具內建立獨立高優先權輕量監測器（或執行緒內無鎖環形紀錄），以 **5 ms / 10 ms 微視窗**讀取各框架執行緒的 `CLOCK_THREAD_CPUTIME_ID`（與 `/proc/<pid>/task/<tid>/schedstat` 的 run-time / wait-time），並同步紀錄每一輪 `group` 的 `start_delay` 與 `cycle_time`。
  - **Burst 事件定義**：任一框架內部執行緒在單一微視窗內 CPU 耗時超過門檻（例如 `> 基線 mean + 5σ` 且絕對值 `> 1 ms`），或任一 `group` 週期出現 `> 2× p99` 的長尾延遲，即自動寫出一筆 **Burst Event Snapshot**（時間戳、執行緒名、CPU 尖峰 ms、involuntary context switches、page faults、同步發生的框架事件標籤）。

#### 機制二：針對 `fw` 已知高風險 Burst 源的主動誘發矩陣（Targeted Fault-Injection Suite）
直接針對 `fw` 原始碼中潛在的非週期／低頻高耗時路徑設計獨立誘發情境，在同時運行 `1 kHz RT group` 的背景中逐一觸發，直接量測「該事件觸發當下的 CPU 尖峰」與「對 1 kHz RT group 抖動的衝擊」：

| 編號 | 已知高風險 Burst 來源（對應原始碼） | 主動誘發方式 | 觀察重點 |
|---|---|---|---|
| B1 | **`timer_loop` 統計視窗掃描**（`container_threads.cpp:189-195`） | 掛載 50–100 個多 handler block + `TiledMap`，觀察每 `stats_window`（1 s）觸發 `detect_blocking`（`std::sort` + 逐 block 加鎖）、`check_threads`（讀 `/proc`）、`check_retained` | `fw:timer` 執行緒尖峰與是否鎖競爭影響 RT `group` |
| B2 | **MCAP `TapRecorder` Chunk 壓縮與 Flush**（`tap_recorder.cpp:98-120`） | 30 Hz 1080p 真實影像 + 20 Hz 點雲開啟 `tap_record: true` | 每次 chunk 壓縮與 `write()` flush 的 CPU burst 大小、持續時間與是否干擾同框 RT 執行緒 |
| B3 | **SHM Ring 動態擴容**（`shm_ring.cpp:246-272` `Writer::grow()`） | 跨框點雲從 256 KB 階躍成長至 8 MB（觸發多次 `shm_open` + `posix_fallocate` + `mmap`） | 傳送執行緒當幀延遲暴衝與 CPU/kernel 時間尖峰 |
| B4 | **COW `TiledMap` 舊版本整批釋放（Destructor Storm）** | 慢速 reader 持有舊快照數秒後釋放，使數萬個已覆寫 tile 在單一執行緒同步解構 | 釋放瞬間該執行緒的 CPU burst 與延遲尖峰 |
| B5 | **`fw::parallel_for` 延遲建池與 Stand-in 執行緒增生**（`container_threads.cpp:23-28`） | 首次呼叫 `parallel_for`、以及資源鎖阻塞觸發 worker pool 建置 stand-in 執行緒 | 執行緒建立瞬間的 CPU 與排程擾動 |
| B6 | **EOS 傳播與重算**（`container_eos.cpp`） | 4 條高頻資料鏈運作中，旁路 driver 突然 `ctx.eos()` 或反覆重啟 | EOS 觸發當下的延遲尖刺與後續吞吐是否退化 |
| B7 | **`config://` 熱更新與 `file_watch`**（`config_plugin.cpp`） | 運行中反覆改寫大型參數檔（100+ 欄位）觸發 YAML 重解析與廣播 | `fw:watch` / worker 解析尖峰 |
| B8 | **Behavior Tree Checkpoint 與 Resync**（`container_taps.cpp`、`bt_exec.cpp`） | 大型行為樹（100+ 節點）開啟 `trace` tap 與週期性 `checkpoint` / 強制掉包觸發 `resync` | Checkpoint 序列化造成的週期性 CPU burst |
| B9 | **Allocator 與 DDS Discovery 風暴** | 大塊影像／點雲高頻配置釋放（glibc `mmap`/`munmap` 門檻）+ 外部 ROS 節點反覆上下線 | 系統態（`stime`）與 `page-fault` burst，對比 `mlockall` 與預配置池效果 |

#### 機制三：Linux 核心級 Call-Stack 歸因（`--perf` 選配模式）
- 執行 `run_bench.py --suite burst --perf` 時，自動以 `perf record -e sched:sched_switch,sched:sched_wakeup,page-faults -g`（或 `perf stat`）側錄，並將偵測到的 Burst Event 時間窗自動過濾出 top call stacks，直接指出「哪個函式造成了該次 3 ms burst」，作為下一階段優化的直接輸入。

---

## 5. 分期實作路線圖（Phases 0–4）

本計畫嚴守「先能準確評估、不混入效能改寫」原則；所有量測結果匯整後，再另開優化計畫依數據排序處理瓶頸。

| 期別 | 主題 | 核心交付項目 | 依賴 |
|---|---|---|---|
| **Phase 0** | **基準測試基礎設施與零侵入觀測點** | 1. 為 `fw` 內部所有執行緒加上 `pthread_setname_np` 命名（`fw:worker-*`、`fw:grp-*`、`fw:timer`、`fw:tap`、`fw:shm-*`、`fw:watch`）。<br>2. 建立 `fw/bench/bench_common.hpp`（高解析度 HDR 延遲統計 `p50/p95/p99/p99.9/p99.99/max`、`/proc` PSS/RSS/SHM/schedstat 讀取、微視窗執行緒 CPU 採樣器、統一 JSON 報告輸出）。<br>3. 建立 `fw/bench/run_bench.py`（環境指紋收集、Release 檢查、`quick/standard/soak` 檔級）與 `fw/bench/compare_bench.py`（版本前後對比報表）。 | 無 |
| **Phase 1** | **Suite 1：穩定性、即時性與優先權基準** | 1. `bench_group_rt`：100/500/1000 Hz `group` 優先權矩陣（G0–G6，含 `cyclictest` 對照、噪音注入、優先權反轉測試）。<br>2. `bench_intrabox`：框內鏈／扇出／`ON_SYNC`／`CALLS`／資源鎖／worker 配比／背壓測試。<br>3. `bench_crossbox`：跨行程 `shm` vs `ros` vs 原生 `rclcpp` 延遲、抖動、動態大小與 crash/restart 恢復測試。 | Phase 0 |
| **Phase 2** | **Suite 2：大容量記憶體佔用與長時 Soak 基準** | 1. 建立真實高熵 1080p/4K `fw::Image` 與 64/128 線動態 `PointCloud2` 產生器。<br>2. `bench_memory_audit`：框內 1→N 零複製驗證、跨框 `PSS + /dev/shm` 放大係數、重複資源／URI 宣告審計、`tap_queue` 上界驗證。<br>3. `bench_memory_soak`：長時複合負載（含 `activate/deactivate` 與重啟循環）與 `PSS`/`Private_Dirty` 線性回歸洩漏斜率分析（選配 `LSan`/`heaptrack`）。 | Phase 0 |
| **Phase 3** | **Suite 3 & 4：CPU 拆解與不定期 Burst 獵捕（重點）** | 1. `bench_cpu_preload`：分段拆解冷／熱啟動（`dlopen` → parse → `configure` → TTFF → 首次 `parallel_for`）。<br>2. `bench_cpu_sustained`：完整 `fw_container` Idle 基線、各頻率每訊息框架稅（含裸機與 `rclcpp` 對照）、含真實 `TapRecorder` 的 tap 持續成本。<br>3. `bench_cpu_burst`：執行緒微視窗 Burst 偵測器 + B1–B9 主動誘發矩陣 + `--perf` call-stack 歸因整合。 | Phase 0, 1 |
| **Phase 4** | **首次基線報告產出與文件化** | 1. 於標準測試機（與容器環境）跑完 `standard` + 至少 1 小時 `soak`，產出 `fw` 第一份官方基準報告（`docs/benchmarks/baseline-<date>.md` 與原始 JSON）。<br>2. 依據實測數據列出 Top 瓶頸清單（例如：實際抓到的最大 burst 來源、記憶體放大熱點、RT 抖動門檻），作為後續「效能優化計畫」的定量輸入。<br>3. 在 `fw/docs/` 補充「如何跑基準測試與判讀即時性／記憶體／Burst 報告」指南（呼應試點評估需求）。 | Phase 1, 2, 3 |

---

## 6. 驗證與驗收條件

本計畫的產出物是「可信賴的量測系統」，因此驗收重點在於**量測工具本身的準確性、可重現性與抓出真實問題的能力**：

1. **量測工具自檢（Calibration & Sanity Tests）**：
   - **人工注入延遲驗證**：在 `bench_group_rt` 內人為注入精準 `2.0 ms` sleep，驗證 HDR 統計與微視窗 Burst 偵測器能準確抓到該次事件且誤差 `< 5%`。
   - **人工注入記憶體洩漏驗證**：在測試 block 內故意每 100 幀漏掉 1 MB，驗證 `bench_memory_soak` 的回歸斜率偵測器能可靠標紅為 Leak（而非誤判為 plateau）。
   - **Zero-page 陷阱驗證**：確認真實影像測試的 `Private_Dirty` / `PSS` 實際反映完整幀大小（例如 1080p BGR8 ≥ 6 MB/幀），而非接近 0。
   - **執行緒歸因驗證**：故意在 `fw:timer` 或 `fw:tap` 模擬一次 5 ms busy loop，驗證 Burst Snapshot 正確指出對應的執行緒名稱與時間戳。
2. **可重現性與無干擾性**：
   - 在相同硬體連續執行 3 次 `quick` profile，確認環境指紋完整、主要指標（`p50`/`p95`、持續 CPU %、穩態 PSS）變異合理且報告 JSON 可直接被 `compare_bench.py` 比較。
   - 確認 `pthread_setname_np` 與可選統計掛鉤在未啟用 benchmark 模式時，對 `fw_core` 既有 `ctest` 與 `bench_hot` 零效能退化。
3. **跨環境適用性**：
   - 支援在一般無特權容器（自動略過需要 `CAP_SYS_NICE` / `mlockall` 的 G4–G6 並明確標記 `skipped: missing CAP_SYS_NICE`）與具 RT 權限之實體機／容器（完整執行 G0–G6 與 `--perf`）兩種環境皆能順利產出報告。
