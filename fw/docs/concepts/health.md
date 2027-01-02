[fw 教學](../README.md) › 概念

# 健康狀態與錯誤處置

每個 block 隨時處於三種健康狀態之一：**ok**、**degraded**（仍在運作，但有異常）、**error**（不能再信任它的輸出）。框架只負責偵測與回報；某種異常是否視為損壞、損壞後如何處置，由開發者在程式與圖檔中決定。框架不會因為例外的次數而自行判定 block 已經損壞，也不會自動重試。

本篇補充[基本概念](basics.md#錯誤處理)中「錯誤處理」一節的細節。整個行程崩潰的處置（`on_crash`）見[優先權與崩潰處理](boxes-ros.md#優先權與崩潰處理)。

## 狀態的來源

一個 block 的狀態可能同時來自好幾個來源。block 的狀態取其中最差的一個，每個來源只清除自己記錄的異常：

| 來源 | 何時記錄 | 轉成 | 何時恢復 |
|---|---|---|---|
| `exceptions` | 處理函式拋出例外，該次執行被略過 | degraded | 一個完整的統計視窗（`stats_window`，預設 1 s）內沒有再發生例外 |
| `input` | `trigger` 或 `sync` 埠超過 `input_timeout` 沒有資料 | degraded | 該埠收到資料 |
| `report` | 處理函式呼叫 `ctx.report(fw::Health::degraded 或 error, "原因")` | 指定的狀態 | 再呼叫 `ctx.report(fw::Health::ok, ...)` |
| `driver` | driver 未呼叫 `ctx.eos()` 就返回，或拋出例外 | error | 重新執行之後 |
| `lifecycle` | `ON_DEACTIVATE` 或 `ON_CLEANUP` 拋出例外，或 `on_error: restart` 的重建失敗 | error | 下一次 `ON_CONFIGURE` 成功 |
| `ros` | ROS 邊界的 QoS 不相容、時間戳記為 0、外部 service 尚未就緒 | degraded 或 error | 問題消失 |
| `ticks` | behavior block 的 `trigger` 或 `wake` 佇列溢出（[behavior block 的行為](behavior-tree.md#behavior-block-的行為)） | degraded | 下一次 activate |

統計會列出 block 的狀態，以及每個非 ok 的來源與訊息；狀態改變時，紀錄中寫一行：

```text
[WARN] [est]: block 'ekf' reports degraded (input): no data on 'gps' for more than 2000.0 ms
[INFO] [est]: block 'ekf' reports ok (input)
```

處理函式拋出的例外只算 degraded。若某種例外代表 block 已經不能用，請在處理函式中自行捕捉，再呼叫 `ctx.report(fw::Health::error, "原因")`。

## 依例外的次數決定

一張影像處理失敗不值得重啟 block，兩秒內的第十張也許就值得。`ctx.exceptions()` 把框架本來就在計的次數交給處理函式，block 不需要自己寫 `try` 與計數：

```cpp
void Detector::on_image(fw::Context& ctx, const fw::Image& image, fw::Optional<Boxes>& boxes) {
    if (ctx.exceptions().recent >= 10)
        return ctx.report(fw::Health::error, "10 exceptions in the last moments");   // 由 on_error 處置
    boxes = detect(image);   // 可能拋出例外：這張影像略過，並計入次數
}
```

| | 計算範圍 |
|---|---|
| `total` | 這個 block 實例建立以來。新的實例（`on_error: restart`，或重新 configure）從 0 開始 |
| `recent` | 進行中的統計視窗，加上前一個。`exceptions` 來源恢復 ok 時即為 0 |

兩者都以整個 block 計：所有處理函式合計；behavior tree 則是所有葉節點合計。處理函式自己即將拋出的那一次還不在內。`fw::ReadContext` 與 `fw::PluginContext` 也有同一個函式。

三種做法的選擇：

- **什麼都不寫**：處理不了的那一筆略過，情形持續多久，block 就 degraded 多久。多數 block 這樣就夠了。
- **在 `catch` 裡呼叫 `ctx.report`**：單憑這一次例外就知道 block 的狀態，例如裝置已經不在了。
- **`ctx.exceptions()`**：單一次例外無妨，重要的是次數。

## input_timeout

`input_timeout` 監看應該持續到達的輸入，只能設在 `trigger` 與 `sync` 埠：

```yaml
blocks:
  ekf: { algorithm: Ekf, input_timeout: { gps: 2s } }
```

計時從 activate 開始，每收到一筆就重新計算。時間依框的 ROS 時鐘，所以重播暫停或放慢時不會誤報。該埠收到資料結束（EOS），或 block 本身已經結束之後，就不再計時，已經記錄的逾時也一併清除，因為上游正常結束並不是異常。

另一個框崩潰而不再重啟時，接收它資料的埠若設了 `input_timeout`，就會在逾時後轉為 degraded，這是得知上游消失的方式之一。

## 對外發布：/diagnostics

每個框把各 block 的健康狀態發布到 ROS 標準的 `/diagnostics`（`diagnostic_msgs/DiagnosticArray`），每個 block 一筆，ok、degraded、error 分別對應 OK、WARN、ERROR，並附上各個非 ok 的來源。狀態改變時立即發布，平時每秒發布一次。`rqt_robot_monitor` 等工具可以直接顯示：

```bash
ros2 topic echo /diagnostics
```

fw editor 的畫布在執行時也依狀態為 block 著色，詳情面板列出各來源的訊息。

## on_error：進入 error 之後

圖檔中每個 block 實例的 `on_error` 決定它進入 **error** 時的處置。degraded 不會觸發它。

```yaml
imu:      { driver: imu, on_error: restart, restart_backoff: 2s }
tracking: { algorithm: tracking, on_error: stop_box }
export:   { algorithm: map_export }                    # on_error: report（預設）
```

| 值 | 行為 |
|---|---|
| `report` | 預設。只回報 |
| `stop_box` | 整個框正常停止（deactivate，已進框的資料處理完），停在 inactive，框的狀態為 error。行程不結束，外部可以經 ROS 2 Lifecycle 再啟用。`mode: job` 下以結束碼 4 結束 |
| `restart` | 在同一個行程內重建這個 block，見下 |

`stop_box` 是處理已知問題的正常流程，與崩潰分開：崩潰由 `on_crash` 處理，行程會被重新啟動。

在畫布上選取單一 block 時，詳細資訊面板的 `on_error` 選單可直接設定此值。選擇 `restart` 時會要求輸入 `restart_backoff`，之後顯示 `max_restarts` 與 `restart_window`；改回 `report` 時會移除 `on_error` 這個鍵；改為 `report` 或 `stop_box` 時，`restart_backoff`、`max_restarts` 與 `restart_window` 會一併移除。ROS 邊界 block 及宣告 `OPTIONS(RESTART_PROCESS)` 的 block 無法選擇 `restart`。

### restart

`restart` 必須同時設定 `restart_backoff`，框架不代為決定等待時間。`max_restarts` 與 `restart_window` 可選，意義與框的 `on_crash` 相同；沒有設定時不設上限，但每次之間都有退避。超過上限即停止重啟，block 維持 error。重啟只在框 active 時進行。

- **driver**：退避之後，以新的執行緒重新執行 driver 函式。
- **algorithm**：block 先停止領取新的資料（資料照常排隊），退避後等目前的處理函式結束，再依序呼叫舊實例的 `ON_DEACTIVATE`、`ON_CLEANUP` 並解構，接著建構新實例、呼叫 `ON_CONFIGURE`、`ON_ACTIVATE`，然後恢復領取資料。新實例的初始化失敗算一次失敗的重啟，退避後再試。

重啟時保留的是**框架持有的東西**：輸入佇列、`latest` 的值、統計（另計重啟次數與時間），以及還沒被取走的呼叫請求。**block 自己的成員變數重新開始。** 舊實例發出、晚到的呼叫回應不會交給新實例。

等待目前的處理函式超過 `stop_timeout` 仍未結束時，框架放棄這次重啟，之後不再嘗試，block 維持 error；此時只能重啟整個框。

ROS 邊界 block，以及宣告了 `OPTIONS(RESTART_PROCESS)` 的 block，不能設定 `restart`，這是載入錯誤。前者沒有可以重建的實例；後者用了框架無法清除的全域或 static 狀態，在同一個行程內重建並不乾淨。

## 停止

框收到停止要求（Ctrl-C、`fw launch` 結束、外部經 Lifecycle 要求 deactivate）時，以下列順序**正常停止**：

1. 停止資料的源頭：driver、計時器，以及 ROS service 入口接收新的請求。
2. 處理完已經進框的資料。
3. 呼叫各 block 的 `ON_DEACTIVATE`。

以上合計不得超過框的 `stop_timeout`（預設 5 s）。含有長時間處理函式（例如全域最佳化）的框應自行調大，`ekf_nav` 的 `est` 框設為 20 s。超過時，因為執行緒無法被強制終止，框的行程以結束碼 3 結束；這是唯一會丟失已進框資料的停止方式，屬於異常。tap 佇列中來不及錄完的項目會被丟棄並計數，但那是觀測紀錄，不是已進框的資料。

停止之後再啟用（deactivate → activate）時，block 的內部狀態與 `latest` 的值都保留。保留的狀態可能已經過時，例如濾波器的上一筆時間；對時間敏感的演算法應以 `ON_ACTIVATE` 自行重置。cleanup 之後再 configure 則是乾淨的重新開始：所有 block 實例、資源、佇列與 `latest` 值都會重新建立。

`fw launch` 的結束碼見[離線評估與 job 模式](recording.md#離線評估與-job-模式)。
