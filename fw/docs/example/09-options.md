[fw 教學](../README.md) › [範例教學](README.md) › 9. 選項與觀察

# 9. 選項、tap 與執行時的觀察

這一步完成後，圖設定了每個框的執行緒數、優先權與崩潰處理，指定了要錄製的資料，並使用過執行時的幾個面板：統計、參數與崩潰清單。

畫布決定圖的**結構**；每個 block、框與資源的**選項**在文字模式填寫。

## 9.1 在文字模式補上選項

按畫布右上角的按鈕切換至文字模式，補上下列內容。`reset`、`ros` 兩行的名稱與兩個資源的選項已在前面幾步寫入，此處一併列出：

```yaml
cores: 8
boxes:
  sense:
    workers: 1
    tap_record: true
  est:
    workers: 3
    stop_timeout: 20s
    tap_record: true
    blocks:
      ekf:   { algorithm: Ekf, input_timeout: { gps: 2s } }
      reset: { ros: nav_reset_in, service: { name: /nav/reset, timeout: 2s } }
    resources:
      grid:  { type: ekf_nav/Grid, policy: versioned, max_retained_tiles: 100000 }
      graph: { type: ekf_nav/PoseGraph, store: "data://graph/graph.txt", create_if_missing: true, backup_on_open: true, keep: 3 }
  mission:
    workers: 2
    on_crash: restart
    restart_backoff: 2s
    tap_record: true
  io:
    workers: 1
    priority: { nice: 10 }
    blocks:
      ros: { ros: nav_ros_out, topics: { pose: /nav/pose, status: /nav/status, map: /nav/map, cmd: /nav/cmd_vel } }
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

| 選項 | 作用 | 說明 |
|---|---|---|
| `cores`、`workers` | 這台機器的核心數與每個框的 worker 執行緒數；總數超過 `cores` 時 `fw check` 會警告 | [分框](../concepts/boxes-ros.md#分框) |
| `stop_timeout` | 框停止時等待處理函式結束的時間 | [圖檔](../reference/graph-file.md) |
| `input_timeout: { gps: 2s }` | `gps` 超過 2 秒沒有資料時，`ekf` 的健康狀態轉為 degraded | [圖檔](../reference/graph-file.md) |
| `on_crash: restart`、`restart_backoff` | 框崩潰後自動重啟 | [優先權與崩潰處理](../concepts/boxes-ros.md#優先權與崩潰處理) |
| `priority: { nice: 10 }` | 調低 `io` 框的優先權 | [優先權與崩潰處理](../concepts/boxes-ros.md#優先權與崩潰處理) |
| `tap_record: true` 與 `taps:` | 該框寫入錄製檔，以及要錄製的輸出、資源、行為樹的 trace 與鍵 | [tap](../concepts/recording.md#tap) |

存檔後畫布與 Problems 面板在半秒內更新。圖檔與參數檔中不認得的鍵一律視為錯誤，並附上行列號與相近的名稱。完成的圖與範例專案的 [`graphs/nav_live.graph.yaml`](../../examples/ekf_nav/graphs/nav_live.graph.yaml) 等價，只有鍵的順序不同。

> **限制** `input_timeout`、框的 `workers`、`on_crash`、資源的 `policy` 與 `store` 以及 `cores` 都沒有對應的介面。`taps:` 可在未執行時於詳情面板設定：點選 block 或資源，勾選輸出、資源或行為樹 trace 的 `record` 與 `publish`，即寫入圖檔的 `taps:`；開啟 `record` 時，若所屬的框未設定 `tap_record: true`，會一併加上。資源的 tap 會詢問 `period`。`checkpoint` 與行為樹的鍵仍須以文字填寫。

## 9.2 執行與統計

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

## 9.3 執行中調整參數

參數檔存檔即生效，不需要重新啟動。也可以在終端機試用新值而暫不寫回檔案：

```bash
fw params set config://ekf.yaml#/r_gps 2.0
```

尚未寫回檔案的修改會讓工具列出現 `N unsaved params`。按下後列出每個檔案與群組的舊值與新值：

![參數面板：兩個檔案各有一筆尚未寫回的修改](../img/ui-params-panel.png)

勾選檔案或群組後，**Commit** 將新值寫回 YAML 檔，**Discard** 放棄並讓執行中的值回到檔案的內容。完整的說明見[執行中調整參數](../concepts/params.md#執行中調整參數)。

> **限制** 面板只處理已經提出的修改；提出新值須在終端機執行 `fw params set`，或直接編輯 YAML 檔。

## 9.4 崩潰與重啟

將 `config/chaos.yaml` 改為 `crash_after_s: 12` 並存檔。`chaos` 在 12 秒後使 `mission` 框崩潰，框依 `on_crash: restart` 重啟，並重複此過程；其餘三個框持續 `active`。工具列出現 `N crashes`，列出每次崩潰的框、pid 與時間，原因須查看終端機的輸出：

![崩潰清單：mission 框的四次崩潰](../img/ui-crash-list.png)

這是分框的用途之一：一個框的崩潰不會影響其他框。確認後將 `crash_after_s` 改回 `0`。

## 確認

- `fw check graphs/nav.graph.yaml` 回報 `ok (4 box(es), 19 block(s))`。
- 執行一段時間後停止，`out/runs/` 下多了一個以時間與圖名命名的資料夾，裡面是 `sense`、`est`、`mission` 三個框的 `.mcap`。

## 延伸閱讀

- [圖檔](../reference/graph-file.md)：所有的鍵
- [行程框與 ROS 邊界](../concepts/boxes-ros.md)
- [除錯](../reference/debugging.md)

---

上一步：[8. 任務](08-mission.md)　下一步：[10. 錄製與重播](10-replay.md)
