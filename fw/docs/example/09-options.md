[fw 教學](../README.md) › [範例教學](README.md) › 9. 選項與觀察

# 9. 選項、tap 與執行時的觀察

這一步完成後，圖設定了每個框的執行緒數、優先權與崩潰處理，指定了要錄製的資料，並使用過執行時的幾個面板：統計、參數與崩潰清單。

畫布決定圖的**結構**。要錄製哪些資料在詳情面板設定（9.1）；框的執行緒數、崩潰處理等選項目前沒有介面，在文字中填寫（9.2）。

> 本步驟的程式碼區塊中，行尾標著 `# ← 新增` 的是這一步要加的行，其餘是前面幾步已有的內容，用來標出貼上的位置。註解貼進檔案也沒有影響。

## 9.1 在介面上指定要錄製的資料

錄製分兩層，兩者都要有才會寫出檔案：

| 設定 | 位置 | 意義 |
|---|---|---|
| `tap_record: true` | 框的選項 | **允許**這個框寫錄製檔。單獨設定時什麼都不錄 |
| `taps:` 的 `record: true` | 圖檔最外層 | **指定**要錄的輸出、資源、行為樹 trace 與鍵 |

錄製檔在第一筆要錄的資料出現時才建立，因此只設 `tap_record: true`、沒有任何 `record: true` 的 tap 時，`out/runs/` 下不會有檔案。

在介面上勾選 `record` 時兩者會一起寫入，不需要手動加 `tap_record`。在**未執行**時依序點選下列項目，於詳情面板的 **Taps** 一欄勾選：

| 點選 | 勾選 | 寫入 `taps:` 的項目 |
|---|---|---|
| `imu` | 輸出 `imu` 的 `record` | `{ output: imu.imu, record: true }` |
| `wheel` | 輸出 `odom` 的 `record` | `{ output: wheel.odom, record: true }` |
| `gps` | 輸出 `fix` 的 `record` | `{ output: gps.fix, record: true }` |
| `lidar` | 輸出 `cloud` 的 `record` | `{ output: lidar.cloud, record: true }` |
| `ekf` | 輸出 `status` 的 `record` 與 `publish` | `{ output: ekf.status, record: true, publish: true }` |
| `grid` | `tap` 的 `record`；詢問 `period` 時輸入 `5s` | `{ resource: grid, period: 5s, record: true }` |
| `mission` | `trace` 的 `record` | `{ trace: mission, record: true }` |

勾選第一個 `record` 時，所屬的框若尚未設定 `tap_record: true`，會一併加上；做完後 `sense`、`est`、`mission` 三個框都有這一行。行為樹 trace 的 `checkpoint` 與行為樹的鍵沒有介面，在 9.2 以文字補上。

## 9.2 在文字中補上框的選項

按畫布分頁標題列右側的 **Open the graph as text** 圖示（或在命令面板執行 `fw: Open the graph as text`），圖檔會以文字在旁邊開啟。依下列各段修改；每段的第一行是檔案中已有的那一行，選取該行後貼上整段即可。

**最上方**，`ros_distro` 之後：

```yaml
cores: 8   # ← 新增
```

**`sense` 框**（`tap_record` 已由 9.1 加上）：

```yaml
  sense:
    workers: 1   # ← 新增
```

**`est` 框**，以及其中的 `ekf`：

```yaml
  est:
    workers: 3          # ← 新增
    stop_timeout: 20s   # ← 新增
```

```yaml
      ekf: { algorithm: Ekf, input_timeout: { gps: 2s } }   # ← 新增 input_timeout
```

**`mission` 框**：

```yaml
  mission:
    workers: 2            # ← 新增
    on_crash: restart     # ← 新增
    restart_backoff: 2s   # ← 新增
```

**`io` 框**：

```yaml
  io:
    workers: 1               # ← 新增
    priority: { nice: 10 }   # ← 新增
```

**`taps:`** 中，9.1 寫入的 `trace` 一行補上 `checkpoint`，並在最後加一行行為樹的鍵：

```yaml
  - { trace: mission, record: true, checkpoint: 2s }   # ← 新增 checkpoint
  - { key: mission/cmd, record: true }                 # ← 新增
```

| 選項 | 作用 | 說明 |
|---|---|---|
| `cores`、`workers` | 這台機器的核心數與每個框的 worker 執行緒數；總數超過 `cores` 時 `fw check` 會警告 | [分框](../concepts/boxes-ros.md#分框) |
| `stop_timeout` | 框停止時等待處理函式結束的時間 | [圖檔](../reference/graph-file.md) |
| `input_timeout: { gps: 2s }` | `gps` 超過 2 秒沒有資料時，`ekf` 的健康狀態轉為 degraded | [圖檔](../reference/graph-file.md) |
| `on_crash: restart`、`restart_backoff` | 框崩潰後自動重啟 | [優先權與崩潰處理](../concepts/boxes-ros.md#優先權與崩潰處理) |
| `priority: { nice: 10 }` | 調低 `io` 框的優先權 | [優先權與崩潰處理](../concepts/boxes-ros.md#優先權與崩潰處理) |
| `checkpoint`、`key:` | 行為樹 trace 的完整狀態間隔，以及錄製樹的一個鍵 | [tap](../concepts/recording.md#tap) |

`workers` 的總數是 7，`opt` 的 `THREADS(2)` 再多一條，合計 8，與 `cores` 相同。存檔後畫布與 Problems 面板在半秒內更新。圖檔與參數檔中不認得的鍵一律視為錯誤，並附上行列號與相近的名稱。

完成後 `taps:` 共 8 行（順序不影響）：

```yaml
taps:
  - { output: imu.imu, record: true }
  - { output: wheel.odom, record: true }
  - { output: gps.fix, record: true }
  - { output: lidar.cloud, record: true }
  - { output: ekf.status, record: true, publish: true }
  - { resource: grid, period: 5s, record: true }
  - { trace: mission, record: true, checkpoint: 2s }
  - { key: mission/cmd, record: true }
```

完成的圖與範例專案的 [`graphs/nav_live.graph.yaml`](../../examples/ekf_nav/graphs/nav_live.graph.yaml) 中除了 `drive` 框（第 11 步）與 `sim:`、`robots:`（第 12 步）以外的部分等價，只有鍵的順序不同。

> **限制** `cores`、框的 `workers`、`stop_timeout`、`on_crash`、`priority` 與 block 的 `input_timeout` 沒有對應的介面；`taps:` 的 `checkpoint` 與行為樹的鍵也須以文字填寫。

## 9.3 執行與統計

回到畫布按 **Run**。四個框的標題依序顯示 `active`，工具列以 `8 / 8 cores` 顯示執行緒的預算。點選 `ekf`，詳情面板列出每個輸入與輸出的頻率、每個處理函式的平均與最長執行時間，面板下半部列出各處理函式的觸發來源、`USES` 與 `EMITS`：

![nav 圖執行中，ekf 的詳情面板；每個輸出有 record 與 publish 兩個開關](../img/ui-run-details.png)

每個輸出下方的 `record` 與 `publish` 是 tap 的開關：圖檔的 `taps:` 已經列出的項目預設勾選，其餘的可以在執行中臨時開啟。終端機同時顯示各框的紀錄，例如 `input_timeout` 設定的 GPS 逾時（`config/sensors/gps.yaml` 的 `dropout_every` 讓 GPS 每兩分鐘中斷 3 秒）：

```text
[fw_container_est-1] [WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[fw_container_est-1] [INFO] [est]: block 'ekf' reports ok (input)
```

執行中修改圖檔不會影響正在執行的圖；畫布會提示「What is running is not this text」，重新 Run 才會套用。

`fw check` 對這張圖會提出幾項關於 `ON_EOS` 的警告：

```text
warning: 'ekf' (Ekf): ON_EOS is never called: ekf (ends) waits for ekf.on_reset waits for reset.call (calls), which never ends. To finish at the end of the data, run a graph without it (mode: job), or do the work in ON_DEACTIVATE
```

這是預期的結果：EKF 提供的服務接到一個永不結束的 ROS service 入口，因此這張現場的圖沒有「資料結束」。下一步的離線評估會使用 `ON_EOS`。

## 9.4 執行中調整參數

參數檔存檔即生效，不需要重新啟動。也可以在終端機試用新值而暫不寫回檔案：

```bash
fw params set config://ekf.yaml#/r_gps 2.0
```

工具列分兩部分：上方的方形按鈕執行動作（Run、Build、New box 等）；分隔線下方的圓角標籤是**通知**，附有圖示並依嚴重程度著色，只在有事要告知時出現，按下後展開對應的清單。尚未寫回檔案的修改會出現 `● N unsaved params` 標籤。按下後列出每個檔案與群組的舊值與新值：

![參數面板：兩個檔案各有一筆尚未寫回的修改](../img/ui-params-panel.png)

勾選檔案或群組後，**Commit** 將新值寫回 YAML 檔，**Discard** 放棄並讓執行中的值回到檔案的內容。結果顯示在通知下方：成功時（如 `✓ 1 change written`）數秒後自動消失；有群組被拒絕或附有說明時保留，按 `×` 關閉。全部寫回或放棄後，標籤與清單一起消失。完整的說明見[執行中調整參數](../concepts/params.md#執行中調整參數)。

> **限制** 面板只處理已經提出的修改；提出新值須在終端機執行 `fw params set`，或直接編輯 YAML 檔。

## 9.5 崩潰與重啟

將 `config/chaos.yaml` 改為 `crash_after_s: 12` 並存檔。`chaos` 在 12 秒後使 `mission` 框崩潰，框依 `on_crash: restart` 重啟，並重複此過程；其餘三個框持續 `active`。工具列的通知出現 `✕ N crashes`，按下後列出每次崩潰的框、pid 與時間，原因須查看終端機的輸出：

![崩潰清單：mission 框的四次崩潰](../img/ui-crash-list.png)

這是分框的用途之一：一個框的崩潰不會影響其他框。確認後將 `crash_after_s` 改回 `0`。

## 確認

- `fw check graphs/nav.graph.yaml` 回報 `ok (4 box(es), 20 block(s))`。
- 執行一段時間後停止，`out/runs/` 下多了一個以時間與圖名命名的資料夾，裡面是 `sense`、`est`、`mission` 三個框的 `.mcap`。`io` 框沒有設定 `tap_record`，也沒有要錄的 tap，因此沒有檔案。

## 延伸閱讀

- [圖檔](../reference/graph-file.md)：所有的鍵
- [行程框與 ROS 邊界](../concepts/boxes-ros.md)
- [除錯](../reference/debugging.md)

---

上一步：[8. 任務](08-mission.md)　下一步：[10. 錄製與重播](10-replay.md)
