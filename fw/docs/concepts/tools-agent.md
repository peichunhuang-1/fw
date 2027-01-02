[fw 教學](../README.md) › 概念

# 編輯器、統計與 fw_agent

開發時使用四項工具：`fw` 命令列、圖形編輯器 fw editor、回放與即時檢視用的 fw viewer，以及在背景執行的 `fw_agent`。本篇說明它們各自依據的資料，以及彼此如何連結。編輯器的操作對照表見[開發工具](../reference/tools.md#fw-editor)，viewer 見 [fw viewer](recording.md#fw-viewer)。

## manifest：工具看到的 block

編輯器的面板、型別清單、埠的型別檢查，以及 `fw check`，都依據 **manifest**，也就是已經建置的 block 的描述：每個 block 的種類、埠、參數結構的欄位與預設值、用到的型別。manifest 由 `colcon build` 產生，以 `fw manifest` 可以列出（JSON）；它合併 `AMENT_PREFIX_PATH` 上所有含有 fw block 的 package，同名的 block 出現在兩個 package 時是錯誤。

因此：

- 新寫的 block 要先建置，並 `source install/setup.bash`，才會出現在面板上。編輯器的 `Build now` 與工具列的建置按鈕做的就是這件事。
- 畫布上只能放已經建置的東西，沒有「草稿」block。還不存在的 block 以 `New block…` 建立：在[區塊編輯器](../reference/tools.md#區塊編輯器)描述它的埠與處理函式，由 fw 寫出可以編譯的骨架。
- `fw types` 列出的型別除了 manifest 中的，還包括專案 `params/`、`types/` 下標頭檔宣告、尚未建置的型別（標示 `(not built)`），所以剛產生的參數結構或型別馬上就能選用。
- block 的埠宣告在 C++ 原始碼中，不在圖檔裡。`Edit block…` 在區塊編輯器裡修改它的註冊，處理函式的本體維持不變；重新建置後畫布才會改變。

## 圖檔與畫布

畫布與文字是同一份 `*.graph.yaml` 的兩種檢視，存檔後兩邊在半秒內同步。在圖的畫布上做的每個修改都由 [`fw graph edit`](../reference/commands.md) 完成，樹分頁的由 `fw tree edit` 完成；終端機或腳本呼叫它們，結果相同；所以在 `fw` 不能執行的地方，畫布不能修改檔案。block 在畫布上的位置另存於 `<圖>.layout.json`，不影響執行，建議納入版本控制。Real 與 Sim 各有一份排版，存在同一個檔案：在其中一邊移動節點或按 Auto layout，不影響另一邊；還沒有在 Sim 排過的圖，Sim 先沿用 Real 的位置。**Auto layout** 以 ELK 的分層佈局重新排列所有節點，機器人節點獨佔最左邊一欄，同一張圖每次排出的結果都相同；連線一律以直角轉折繞過節點，排出的線路一併存入版面檔；手動移動節點後，相連的線改由畫布即時以直角繞行，自身迴圈與折返的線會繞到節點外側。行為樹編輯器的資料視圖亦提供相同的 **Auto layout** 與直角連線。縮小檢視全圖而文字過小時，按住 Alt（macOS 為 Option）即在游標處顯示放大鏡，鏡內以原尺寸的九成重新繪製節點，文字清晰可讀；按住 Alt 並轉動滾輪可調整鏡內倍率，點選左下角縮放按鈕旁的放大鏡圖示則可使其常駐。放大鏡不攔截滑鼠操作，且在文字已可閱讀的縮放比例下不會出現；圖編輯器、行為樹及其資料視圖皆適用。Problems 面板與 `fw check` 使用同一套載入時檢查，所以畫布上沒有問題的圖，`fw check` 也會通過。

按 **Run** 等同於 `fw launch`：先做同一套檢查，再產生 launch 檔並啟動。輸出同時寫到 `.fw/launch/<圖>-<hash>.log`（[除錯](../guides/debugging.md#紀錄檔)）。

圖在執行中不能修改：增減 block、改連線都要重新啟動該框。各框回報執行中的圖檔 hash；與編輯器目前的內容不同時，畫布提示「What is running is not this text」，重新 Run 才會套用。參數則不同，可以熱更新（[參數](params.md)）。

## 執行時的統計

點選執行中的 block，詳情面板列出它的統計。統計以固定大小的計數器與直方圖累計，讀取時不會延後排程；預設的佇列會丟資料，統計的用途之一即是使丟棄可被察覺。

在終端機以 `fw stats` 看頻率、筆數與遺失（[命令列](../reference/commands.md)）。

| 對象 | 內容 |
|---|---|
| 輸入埠 | 收到的筆數、佇列溢出與排空時丟棄的筆數；**等待時間**（資料可以執行到開始執行，即排程造成的延遲）與**受阻時間**（資料到達到可以執行，只計等過 `latest` 的資料），兩者分開統計 |
| 輸出埠 | 送出的筆數；**資料年齡**（送出時的 ROS 時鐘減去時間戳記），包含框架之前的感測器與 driver 延遲 |
| 處理函式 | 呼叫次數、例外次數、執行時間；被合併或丟棄的 `PERIOD` 觸發 |
| `CALLS`、`SERVES` 埠 | 送出的呼叫與各種結果的次數、遲到的回應；逾時後才輪到而沒有執行的請求 |
| 跨框連線 | 送出與收到的筆數、序列化的時間與大小、傳輸中遺失（序號的缺口）、依原因的拒收 |
| tap | 排隊、錄下、發布、丟棄、失敗的筆數與位元組數 |
| 健康狀態 | 狀態與各個非 ok 的來源（[健康狀態與錯誤處置](health.md)） |

延遲以平均、p95 與最大值表示，解析度約 12%。樣本少於 20 筆時，p95 就是最大值，並附上樣本數。

資料年齡只在實際時間、且時鐘與時間戳記同步時有意義；演算法覆寫了時間戳記、`PERIOD` 的輸出，以及 `lossless` 的重播，數字的意義都不同。

統計的視窗由框的 `stats_window`（預設 1 s）決定，例外造成的 degraded 何時恢復也依它。[等待時間的偵測](algorithm-class.md#等待時間的偵測)至少要有 `detection_min_samples`（預設 20）筆樣本才會判斷。

## fw_agent

`fw_agent` 是執行中的圖與工具之間的控制通道。編輯器的統計、tap 開關、參數面板與崩潰清單，`fw params`、`fw ps`、`fw stop`、`fw stats`、`fw tap`、`fw crashes`，以及 viewer 的即時檢視，都經由它與各框溝通。

- **每台機器、每個使用者一個。** 它只開一個本人可以讀寫的 unix socket（`/tmp/fw-$(id -u)/`，設有 `XDG_RUNTIME_DIR` 時在 `$XDG_RUNTIME_DIR/fw/`），不開任何網路埠，也不需要 token。遠端開發經由 VS Code Remote 連到那台機器。
- **需要時自動啟動。** 每個框在 configure 時、`fw params` 與編輯器在使用時，若找不到它就在背景啟動。它不在 launch 檔內，所以一個 launch 停止不會連帶停掉其他專案正在用的 agent。
- **閒置時自行結束。** 沒有任何連線、也沒有進行中的檔案寫入，持續 60 秒後結束。
- **它負責的事**：暫存與寫回參數（`.fw/pending/`、`.fw/history/`，它是這些檔案唯一的寫入者）、記錄崩潰（`crashes.jsonl`，最近 50 筆）、轉送統計與 tap 的開關。框重新啟動時只讀參數檔，因此沒有 agent 時圖仍能執行，只是不能線上調整參數，也沒有崩潰紀錄。
- **不影響即時性。** 框在獨立的低優先權執行緒處理控制請求；統計只在有人訂閱時每秒推送一次。客戶端讀得太慢時，agent 略過它的統計，不會拖慢其他連線。
- **多個客戶端**同時修改同一個參數時，後寫的覆蓋先寫的，其他客戶端會收到通知。

崩潰的判斷不依賴逾時：框正常結束前會先告知 agent，沒有告知就斷線即是崩潰。卡住而沒有崩潰的框不在此列。

機器人上的其他程式要啟用或停用一個框，不經過 `fw_agent`，而是使用 ROS 2 Lifecycle 的標準 service：每個框本身就是一個 Lifecycle Node。要對圖內的演算法下指令（例如結束建圖），則經由 ROS service 入口呼叫圖內 `SERVES` 的 block（[ROS service 與 TF](boxes-ros.md#ros-service-與-tf)），那是資料流的一部分。

## 擴充功能的設定

| 設定 | 預設 | 意義 |
|---|---|---|
| `fw.setupScript` | `install/setup.bash` | 提供 fw 執行環境的腳本；相對路徑從工作區根目錄起算 |
| `fw.baseImage` | 空（即 fw 該版本的發行映像 `ghcr.io/peichunhuang-1/fw-humble:<擴充功能的版本>`） | 本機沒有安裝 fw 時，`fw: New project` 以這個映像建立專案。它只決定由哪個映像執行 `fw new`；產生的 `.devcontainer/Dockerfile` 一律以發行映像為基底，要改用本機建置的 `fw-humble:<版本>`，在主機設定 `FW_IMAGE` 再重建容器（[升級 fw](../guides/upgrade-fw.md#開發容器)） |
| `fw.viewer.live.channelBudgetMB` | 16 | 即時檢視中每個 channel 最多保留的資料量，超過時先丟最舊的 |
| `fw.viewer.live.totalBudgetMB` | 256 | 即時檢視合計最多保留的資料量 |
