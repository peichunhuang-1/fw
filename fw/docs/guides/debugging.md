[fw 教學](../README.md) › 操作指南

# 除錯

## 從哪裡著手

| 現象 | 先檢查 |
|---|---|
| 圖無法啟動 | `fw check <圖>` 的輸出，或 `fw launch` 開頭的錯誤 |
| 找不到 block | 是否已重新建置並 `source install/setup.bash`；以 `fw manifest` 列出所有已知的 block |
| block 沒有被呼叫 | 它用到的 `latest` 埠是否從未收到資料（[latest 埠](../concepts/algorithm-function.md#latest-埠)）；`sync` 的各路時間戳記是否對得上 |
| 資料變少 | 佇列深度，預設只有 1（[佇列](../concepts/algorithm-function.md#佇列)）；詳情面板中的丟棄筆數 |
| 內部的值不正確 | 開啟 tap 後以 `ros2 topic echo /fw/tap/...` 觀察；或在 block 中以 `printf` 輸出，並呼叫 `fflush(stdout)` |
| 健康狀態異常 | `ros2 topic echo /diagnostics` |
| 修改參數沒有效果 | 該參數是否只在 `ON_CONFIGURE` 使用；`fw params diff` 是否有暫存的修改 |
| `ON_EOS` 沒有被呼叫 | 上游是否真的會結束。Ctrl-C 不是資料結束 |
| job 不結束 | 是否有 driver 未呼叫 `ctx.eos()`，或圖上接有 ROS 輸入 |
| Ctrl-C 後很久才停止 | driver 是否阻塞於沒有逾時的讀取 |
| 行程消失 | 結束碼、崩潰紀錄、gdb（見下） |
| 樹沒有輸出 | 葉節點必要的輸入是否一直沒有值；統計中的 `missing_input` |
| 樹的根節點停在 RUNNING | 是否有新的資料引發 tick（[樹檔](../concepts/behavior-tree.md#樹檔)） |
| 編輯器本身異常 | Output 面板的 `fw` 頻道；`Developer: Toggle Developer Tools` 的 Console |

## 紀錄檔

| 內容 | 位置 |
|---|---|
| 從畫布 Run 的輸出 | `<專案>/.fw/launch/<圖>-<hash>.log` |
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
