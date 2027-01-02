[fw 教學](../README.md) › 參考

# 已知限制

- macOS 上的 Docker 在虛擬機內執行，host network 無法存取實體感測器，只適用於開發與重播。連接硬體時請以 Remote-SSH 在機器人上開發。
- `fw new` 產生的 `.devcontainer` 寫明了建立當時的映像版本；框架升級後，既有專案須自行修改 `FROM`。
- 基底映像只存在於建置它的機器上，目前沒有 registry，更換機器時需要重新建置。
- `realtime` 優先權為軟即時，不保證硬即時。
- 對外的通訊目前只有 ROS 2；跨框的每筆資料都經過序列化，框架不提供跨框的背壓。
- 共享記憶體的跨框連線（`prod`、`link: shm`）只限同一台機器，每個輸出占用兩、三筆訊息大小的 `/dev/shm`，接收端落後時更多；沒有 `--ipc=host` 的容器只有 64 MB（`fw new` 的開發容器有）（[同機快速連線](../concepts/boxes-ros.md#同機快速連線)）。
- 回放的內容限於行為樹與 tap 錄下的資料。圖層級的統計（丟棄筆數、延遲、健康狀態）與生命週期事件沒有錄進錄製檔。
- 即時串流在框端每個 channel 使用固定 16 MB 的佇列。viewer 處理不及時，一般的 channel 丟棄最舊的資料，行為樹則補送 checkpoint 並標示缺資料。
- 編輯器中沒有參數的表單；參數以 `fw params` 或直接編輯 YAML 的方式修改。
- 圖檔的下列設定還不能在畫布上改，要在文字模式填寫（[圖檔](graph-file.md)）：
  - 框：`workers` 以外的設定，例如 `priority`、`on_crash`、`stop_timeout`；
  - block：`threads`、`max_wait`、`input_timeout`、`watchdog`、`actuate`、`period`、`max_restarts`、`restart_window`，以及內建 block 的 `op` 與 `init`；
  - 資源的 `copy_on_open`、`validate`；連線的 `link`；寫入資源的 `queue`；
  - 圖的 `mode`、`cores`；tap 的 `checkpoint`。
- 建置按鈕僅位於圖的畫布，樹分頁沒有此按鈕（[A1.1](../example/a1-bag-driver.md#a11-建置)）。
- 行為樹經「匯出、以 Groot2 編輯、再匯入」的流程時，Groot2 是否保留 fw 的註解尚未驗證（[與 BehaviorTree.CPP、Groot 互通](../concepts/behavior-tree.md#與-behaviortreecppgroot-互通)）。

下列功能有自動測試涵蓋，但本教學的範例沒有實際執行過，使用時請對照所列的標頭檔或測試：

| 項目 | 參考 |
|---|---|
| `FW_REGISTER_ROS_SERVICE_OUT` | `fw/tests/test_ros_services.cpp` |
| `tf_in`、`tf_buffer` | `fw/include/fw/ros/tf.hpp`、`fw/tests/test_ros_tf.cpp` |
| `fw::WriteFile<T>` | `fw/include/fw/write_file.hpp`、`fw/tests/test_plugin_writes.cpp` |
| `fw::WorkingSet`（[分塊地圖](../concepts/tiled-map.md#大於記憶體fwworkingset)） | `fw/include/fw/working_set.hpp`、`fw/tests/test_working_set.cpp` |
| plugin 的 `PARAMS`、`ONE_INSTANCE`；`PERIOD` 的 `catchup` | 對應的 `fw/tests/test_*.cpp` |
| 樹檔的 `resources:`、`sync:`、`tick: period`、`wake` 輸入 | `fw/tests/test_behavior.cpp` |
| fw editor 與 fw viewer 中[範例教學](../example/README.md)沒有操作到的部分：viewer 的影像面板、面板的拖動排序與 **Restore project layout**、樹分頁的 `New block…`（BT leaf）、`Create this block's source file`、`Export as BehaviorTree.CPP XML` | `fw/editor/test/manual/README.md` 的手動確認清單 |
| 以 `foxglove_bridge` 即時觀察 tap | 未在 fw 的容器內實際執行 |
