[fw 教學](../README.md) › 操作指南

# 除錯

## 從哪裡著手

| 現象 | 先檢查 |
|---|---|
| 圖無法啟動 | `fw check <圖>` 的輸出，或 `fw launch` 開頭的錯誤 |
| 找不到 block | 是否已重新建置並 `source install/setup.bash`；以 `fw manifest` 列出所有已知的 block |
| block 沒有被呼叫 | [handler 一直不執行](#handler-一直不執行) |
| 資料變少 | `fw stats` 的 lost 與 dropped；[資料變少](#資料變少) |
| 內部的值不正確 | [數值看起來不對](#數值看起來不對) |
| SCHED_FIFO 或 "late" 的警告 | [即時排程的警告](#即時排程的警告) |
| 健康狀態異常 | `ros2 topic echo /diagnostics` |
| 修改參數沒有效果 | 該參數是否只在 `ON_CONFIGURE` 使用；`fw params diff` 是否有暫存的修改 |
| `ON_EOS` 沒有被呼叫 | 上游是否真的會結束。Ctrl-C 不是資料結束 |
| job 不結束 | 是否有 driver 未呼叫 `ctx.eos()`，或圖上接有 ROS 輸入 |
| Ctrl-C 後很久才停止 | driver 是否阻塞於沒有逾時的讀取 |
| 畫布上顯示「Box … did not start」或「ended with exit code …」 | 冒號後面就是那個框的錯誤；其他框會繼續跑，但收不到它的資料，lockstep 時世界每一步也都在等它。修正後按 Stop 再重新 Run |
| 行程消失 | `fw crashes`、結束碼、崩潰紀錄、gdb（見下） |
| 樹沒有輸出 | 葉節點必要的輸入是否一直沒有值；統計中的 `missing_input` |
| 樹的根節點停在 RUNNING | 是否有新的資料引發 tick（[樹檔](../concepts/behavior-tree.md#樹檔)） |
| 圖、樹或錄製檔的分頁一直停在「Loading…」，或說畫不出來（could not be drawn） | 關掉分頁再打開，或按 **Draw again**；檔案沒有被改動。如果又發生，Output 面板有錯誤內容：`fw` 頻道，錄製檔則是 `fw viewer` 頻道 |
| 刪掉專案、在同一路徑重新建立後，VS Code 在 container 裡看不到任何檔案 | 開到的是舊專案的 container，它掛載的是已刪除的資料夾；檔案都還在主機上。在那個視窗執行 **Dev Containers: Rebuild Container**。fw-host 的 `fw: New project…` 建立專案時會找出這種舊 container，並詢問是否移除 |
| 編輯器本身異常 | Output 面板的 `fw` 頻道；`Developer: Toggle Developer Tools` 的 Console |

## handler 一直不執行

依序檢查，每一步排除一個原因。

1. **先問 `fw check`。** 執行 `fw check --explain <圖>`。下列警告各自指出一個無法執行的 handler：
   - `input 'b.x' is not connected; its handler is never triggered by it`：把 trigger 輸入接上，或從 block 拿掉它。
   - `latest input 'b.x' is not connected and has no INIT; handler 'on_y' will never run`：handler 要等它用到的每個 `latest` 輸入都有值才會執行。把它接上、給它 `INIT`，或設為 optional（[latest 埠](../concepts/algorithm-function.md#latest-埠)）。
   - `sync input 'b.x' is not connected; its group could never align`：`sync` 組的每個輸入都必須接上（[sync](../concepts/algorithm-function.md#sync)）。

   `fw explain <代碼>` 會更詳細地說明一個代碼，`fw explain --list` 列出所有代碼；編譯與載入時的訊息見[錯誤訊息](../reference/errors.md)。
2. **執行中看計數。** 在畫布上點選 block：詳情面板列出每個埠的頻率與筆數。trigger 輸入的筆數一直是 0 的話，問題在上游：點選餵它的 block 看輸出的筆數，一路往回找到來源。
3. **看框的狀態。** 框的標題列顯示它的 lifecycle 狀態。送到不是 `active` 的框的資料會被拒收；輸入結束時，框的報告會寫 `turned away (box not active, wrong type or malformed)`。
4. **`sync` 輸入要看時間戳記。** 所有輸入的時間戳記對得上，才會湊成一組。一直對不上時，執行中會警告一次：`sync block 'b': items are being dropped and no group of 'left', 'right' has formed yet; check that the stamps of these ports line up`。設為 `stamp: header` 的 ROS 輸入會丟掉 `header.stamp` 為 0 的訊息，並說 `received header.stamp 0 and dropped it`；在那個輸入改設 `stamp: header_or_receive`。
5. **group 裡的 block 要看 group。** group 的 block 依 group 的週期執行；group 的詳情面板列出週期數與延遲啟動的次數（[控制迴圈](../concepts/control-loop.md#抖動與超時)）。

## 資料變少

- 輸入結束時，框會報告它掉了什麼：`box 'b' lost N of its message(s) (received M): ...`，並寫出每個原因：
  - `dropped by full input queues (b.x 12)`：那個輸入的佇列跟不上它收到的頻率。在圖檔的 block 上加大，`queue: { x: 8 }`（[圖檔](../reference/graph-file.md)），或在 block 裡以 `QUEUE` 宣告（[佇列](../concepts/algorithm-function.md#佇列)）。預設深度是 1。
  - `dropped at the ROS boundary (waiting for a worker; more workers would take them)`：加大框的 `workers`。
  - `lost on the way (sequence gaps, or not arrived within eos_timeout)`：跨框的連線掉了訊息，或結束時訊息還沒送到。
- 執行中，詳情面板列出每個輸入的丟棄筆數。
- 佇列深度 1 的回饋迴圈本來就會丟：`fw check` 會警告 `R5: trigger input 'b.x' is on a cycle with queue depth 1; feedback events may be dropped`。

## 數值看起來不對

1. 對輸出開 tap。在 block 的詳情面板中勾選該輸出 tap 的 **publish**，或執行 `fw tap --output <block>.<埠> --publish on`，然後讀取：`ros2 topic echo /fw/tap/<框>/<block>/<埠>`（[tap](../concepts/recording.md#tap)）。
2. 要看隨時間的變化，改勾 **record**（框要有 `tap_record: true`；開關會自動寫上）。之後每次執行會在 `out/runs/` 留下錄製檔：以 fw viewer 開啟並畫出該埠（[fw viewer](../concepts/recording.md#fw-viewer)）。
3. 在 block 裡 `printf` 並 `fflush(stdout)`；輸出在執行的紀錄檔裡（見下方）。

## 即時排程的警告

- `cannot use realtime scheduling (SCHED_FIFO 80): Operation not permitted; grant it with ...`：容器沒有即時優先權的權限，group 改以一般排程執行。`fw new` 會在 `.devcontainer/devcontainer.json` 的 `runArgs` 寫上 `"--cap-add=SYS_NICE"` 與 `"--ulimit=rtprio=99"`；缺少的話補上，再執行 `Dev Containers: Rebuild Container`。
- `a cycle started 0.4 ms late, more than 10% of its period of 2 ms`：group 的執行緒沒有及時被排上。沒有即時優先權、或機器忙碌時會出現。門檻是 group 的 `jitter_warn`，預設 10%（[抖動與超時](../concepts/control-loop.md#抖動與超時)）。

## 建置失敗或找不到 block

- `no sources under drivers/, algorithms/, ...`：專案裡一個 block 的 `.cpp` 都沒有；`fw_add_blocks()` 至少需要一個。
- 建置輸出中的 `-- GLOB mismatch!` 是 CMake 發現了新檔案，不是錯誤。
- `fw manifest` 裡沒有某個 block：建置後在那個終端機 `source install/setup.bash`。畫布的 **Build** 會建置，完成後 palette 就會出現新的 block。
- 已安裝套件的 block 不見了：`fw packages` 列出每個套件的 `abi=`，以其他 fw ABI 建置的會多一行 `! ABI mismatch: ...`。在這個 fw 上重新建置那個套件，或安裝它對應這個 fw 的版本。

## 紀錄檔

| 內容 | 位置 |
|---|---|
| 從畫布 Run 的輸出 | `<專案>/.fw/launch/<圖>-<hash>.log`；前五次的輸出是 `<圖>-<hash>.1.log`（最近一次）到 `.5.log` |
| 執行時產生的 launch 檔 | `<專案>/.fw/launch/<圖在專案內的資料夾>/<圖>.launch.py`，例如 `.fw/launch/graphs/nav_live.launch.py`（`fw launch --no-run` 與「Export the launch file」產生的則在圖檔旁） |
| ROS launch 的紀錄 | `~/.ros/log/` |
| `fw_agent` 的紀錄 | `/tmp/fw-$(id -u)/agent.log`（設有 `XDG_RUNTIME_DIR` 時在 `$XDG_RUNTIME_DIR/fw/`） |
| 崩潰紀錄（最近 50 筆） | 同一資料夾的 `crashes.jsonl` |
| colcon 的建置紀錄 | `<專案>/log/latest_build/<專案>/stdout_stderr.log` |

容器重建後 `/tmp` 與 `~/.ros` 都會清空，專案內的 `.fw/` 則保留。

## 使用 gdb

1. 確認開發容器有 ptrace 的權限：`.devcontainer/devcontainer.json` 的 `runArgs` 中要有 `"--cap-add=SYS_PTRACE"`，修改後執行 `Dev Containers: Rebuild Container`。缺少時 gdb 回報 `ptrace: Inappropriate ioctl for device`。
2. 以帶有除錯符號的方式建置，並安裝 gdb：

   ```bash
   sudo apt-get update && sudo apt-get install -y gdb
   colcon build --cmake-args -DCMAKE_BUILD_TYPE=RelWithDebInfo && source install/setup.bash
   ```

3. 每個框有兩個行程：外層負責監督與重啟，實際執行 block 的內層帶有 `--child` 參數。要附加的是內層：

   ```bash
   sudo gdb -q -p "$(pgrep -f -- '--child.*--box est' | head -1)" -ex 'handle SIGPIPE nostop' -ex continue
   ```

不要以 gdb 直接啟動 `fw_container`：外層會 fork 出內層，gdb 結束後內層仍留在背景。基底映像中的框架是 Release 建置，框架內部只能看到函式名稱，沒有行號。

## 回報問題

回報框架的問題時，請附上：重現的步驟與圖檔；`fw check <圖>` 的輸出；`fw launch` 的輸出（或 `.fw/launch/*.log`）與結束碼；發生崩潰時的 `crashes.jsonl` 與 gdb 的 `bt`；以及環境資訊（`docker image inspect ghcr.io/peichunhuang-1/fw-humble:<版本> --format '{{.Architecture}} {{.Created}}'`，主機為 macOS 或 Linux）。編輯器的問題另附 Output 面板 `fw` 頻道與 Developer Tools Console 的內容。
