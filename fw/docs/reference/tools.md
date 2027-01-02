[fw 教學](../README.md) › 參考

# 開發工具

## fw scaffold

`fw scaffold` 依指定的埠產生 block 的骨架：

```bash
fw scaffold scale --kind algorithm --input x=fw/int32 --output y=fw/int32
fw scaffold smooth --kind algorithm --input pose=fw/Pose:trigger --input gain=fw/float64:latest \
    --resource map=ekf_nav/Grid:read --output out=fw/Pose
fw scaffold beat --kind algorithm --period 100ms --output n=fw/int32
fw scaffold fusion --kind algorithm --class --input a=fw/int32 --input b=fw/float64 --output y=fw/float64
fw scaffold dock_free --kind bt_condition --input level=fw/float64
fw scaffold wheel_motors --kind algorithm --input cmd=demo/WheelSpeeds --input params=demo/WheelParams:latest \
    --output out=demo/MotorCommand:device --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms
fw scaffold wheel_bus --kind device --input params=demo/BusParams:latest --input cmd=demo/MotorCommand \
    --output speeds=demo/WheelSpeeds --period 10ms
```

埠寫作 `<埠>=<型別 ID>[:<角色>]`。`--input` 的角色是 `trigger`、`latest` 或 `sync`，`--resource` 的角色是 `read` 或 `write`，`--output` 寫 `:device` 表示它寫 device。`--kind` 可以是 `algorithm`、`driver`、`device`、`bt_action`、`bt_stateful` 或 `bt_condition`。有多個觸發來源時必須加上 `--class`，每個來源各得到一個處理函式。

algorithm 有 `:device` 的輸出時是寫 device 的 algorithm（致動者），一律是有 `SAFE_STOP` 的 class：每個不是 `latest` 的 `--input` 是一個命令，各得到一個 `ON` 處理函式，EMITS 全部的輸出；`SAFE_STOP` 只 EMITS `:device` 的輸出；`--emergency` 是緊急停止的輸入，`--watchdog <埠>=<時間>` 是命令埠的 `WATCHDOG`，兩者都要有 `:device` 的輸出；停止值留空待填。不接受 `--period`、`--class`。device（寫在 `devices/<名稱>/`）一律是 class：`--output` 是它讀的東西（`ON_READ`），每個不是 `latest` 的 `--input` 是它寫的通道（`ON`），`latest` 的 `--input` 是參數，由 `ON_CONFIGURE` 開連線時取用；`--period` 是它在 group 外讀取的 `PERIOD`，不給時由圖上的 `period:` 或 group 決定；不接受 `--resource`、`--class`（[Device 與致動者](../concepts/device.md)、[控制迴圈](../concepts/control-loop.md)）。

骨架中無法判定之處會寫成以 `TODO_` 開頭的名稱，不修改就無法編譯；這是刻意的設計。型別與角色都交代清楚時，產生的檔案可以直接建置，只剩下處理函式內的 `// TODO:` 註解。檔案開頭的註解列出 `CMakeLists.txt` 與 `package.xml` 需要補上的相依套件。

可用的型別以 `fw types` 列出：fw 與 ROS 的型別、已建置的 block 用到的自訂型別，以及專案 `params/`、`types/` 下標頭檔宣告的型別（即使還沒有 block 使用，標示為 `<package> (not built)`）。寫在其他資料夾、尚未被已建置的 block 使用的型別不在其中，第一次使用時直接寫出型別 ID；專案自己的 `.msg` 寫成 `<package>/msg/<名稱>`。

參數結構與簡單的資料型別也可以由它產生：

```bash
fw scaffold FilterParams --kind params --field gain:double=0.5 --field window:int
fw scaffold Goal --kind type --field x:double=0 --field y:double=0
fw scaffold DriveGeometry --kind hardware --field wheel_radius:double:m --field max_speed:double:rad/s
```

第一行寫出 `params/filter_params.hpp` 與它的 `FW_PARAMS`，第二行寫出 `types/goal.hpp` 與它的 `FW_REGISTER_TYPE`（型別 ID 為 `<package>/Goal`）；結構放在以 package 為名的命名空間。欄位的型別是 `bool`、`int`、`double` 或 `string`，其他型別請在檔案中自行補上。參數欄位未指定預設值時，參數檔必須提供該值。

第三行寫出 `params/drive_geometry.hpp` 與它的 `FW_HARDWARE`（[來自機器人的硬體參數](../concepts/params.md#來自機器人的硬體參數)）。值來自機器人，所以欄位沒有預設值。`int` 與 `double` 寫成 `<名稱>:<型別>:<單位>`，單位是 `m cm mm rad deg s ms kg m/s rad/s rpm N N*m A V Hz 1` 之一；`bool` 與 `string` 沒有單位。

### 以 spec 產生

旗標說不了的部分（class 的 handler、埠與 block 的選項、型別的選項、列舉、`.msg`、fs plugin、ROS 邊界）以 spec 描述：一份 JSON，`fw scaffold --spec` 依它寫檔，寫法與規則見 [spec](spec.md)。先用 `fw spec check` 確認，它不寫檔：

```bash
echo '{"fw_spec": "1.2", "kind": "enum", "name": "Mode", "values": ["AUTO", "MANUAL"]}' | fw spec check
echo '{"fw_spec": "1.2", "kind": "enum", "name": "Mode", "values": ["AUTO", "MANUAL"]}' | fw scaffold --spec -
```

旗標的 `fw scaffold` 也是先把旗標轉成 spec 再產生，兩者寫出的檔案相同。spec 留下沒給的部分（角色、存取方式、型別）時，fw 一樣寫上 `TODO_` 開頭的名稱，`fw spec check` 對每一處給 warning；`fw scaffold` 寫檔時也印出同樣的 warning（`fw scaffold: warning: ...`，用旗標或 `--spec` 都一樣）。

## fw editor

本節是編輯器操作的對照表；完整的操作流程與畫面見[範例教學](../example/README.md)；編輯器依據什麼、執行中如何經 `fw_agent` 與各框連線，見[編輯器、統計與 fw_agent](../concepts/tools-agent.md)。

在容器內開啟 `*.graph.yaml` 時，預設以畫布顯示，右上角的按鈕可切換回文字。專案尚未建置時，畫布會提示先執行 `colcon build`，且左側面板是空的，連內建 block 也沒有：按畫布工具列的 **Build**，建置完成後面板會列出專案的 block 與內建 block。

| 目的 | 操作 |
|---|---|
| 建立圖 | 命令面板的 `fw: New empty graph` 詢問名稱，寫出 `graphs/<名稱>.graph.yaml`，內含一個空的 box `main`；雙擊 box 的名稱可改名 |
| 加入 block | 從左側面板拖到畫布上。拖進框內即屬於該框；拖到框外時從既有的框中選一個，或選 `New box…`。框隨內容變大，會蓋到 robot 節點時，robot 節點讓到旁邊 |
| 連線 | 從埠拖到埠。型別不符時當場拒絕。一個輸入埠只接一條連線：第二條會畫上但標為錯誤（fan-in）；把第二個來源接到另一個 block，或用 `fw/Merge` 合併兩者（[基本概念](../concepts/basics.md)） |
| 刪除、改名 | 選取後按 Delete；雙擊名稱改名，相關的連線一併更新 |
| 選取連線 | 滑鼠靠近連線時，最近的那條亮起，點一下選取的就是它。幾條連線重疊時，滑鼠旁的提示寫出這是其中的第幾條，在原處再點一次即換到下一條 |
| 查看選取的東西 | 點選 block、resource、群組，或樹分頁裡的節點與鍵：右上角的 **Details** 列顯示它的名稱，預設收合。點這一列打開詳情面板；打開之後，之後選取的東西也都顯示詳情，直到再次收起 |
| 接上 URI | 在埠上按右鍵，選 `Connect a URI...`。只列出符合該埠型別的：參數列 `config/` 的檔案，檔案系統 plugin 能讀或能寫的型別列它的檔案，有 `.msg` 形式的型別列 `state://` 與 `out://`。還沒有的檔案選 `New <前綴>://...` 再輸入檔名；沒有任何 URI 能接時，編輯器會說明原因 |
| 替換 block | 在 block 上按右鍵，選 `Replace block...` |
| 建立新 block 或型別 | 面板的 `New block…`：先選種類，再到[區塊編輯器](#區塊編輯器)完成。種類包含 block（`algorithm`、`device`、`driver`、`mcap_driver`、`fs_plugin`、ROS 邊界）、行為樹（`tree`）、型別（`type`、`params`、`hardware`、`enum`、`msg`、`service`、`file_validator`），以及只存在於世界的感測器 |
| 修改 block 的埠與選項 | 在 block 上按右鍵，選 `Edit block…`（[修改既有的 block](#修改既有的-block)） |
| 選擇要重播的錄製檔 | mcap driver 拖進框時詢問播放哪個檔、每個輸出播放哪個 topic；之後在詳情面板按 `Change…`，或按右鍵選 `Recording and topics...`（[重播](../concepts/recording.md#重播)） |
| 建立控制迴圈的 group | 選取 group 的成員（device 與 algorithm），右鍵或工具列的 `New group`，回答名稱、週期與選填的設定；不能組成 group 時立即說明原因。group 在圖上收合成一個節點：拖曳它一起移動成員，把 block 拖到它上面即加入，點它開啟詳情面板，雙擊開啟只有成員的分頁，在那裡的詳情面板按 `Take out` 移出，按 Ctrl+S（Cmd+S）儲存整張圖（[控制迴圈](../concepts/control-loop.md#在編輯器裡建立)） |
| 加入行為樹 | 面板的「tree」一組列出 `graphs/` 下的樹檔，拖入框內。雙擊 tree block 開啟樹分頁 |
| 檢視問題 | Problems 面板，或畫布右上角的問題清單。清單中，問題下面的 **Why, and how to fix it** 說明原因與最小的修法，和 [`fw explain`](commands.md) 相同 |
| 啟動與停止 | 工具列的 Run 與 Stop，輸出顯示於下方的終端。在終端機以 `fw launch` 啟動的圖，也能在這裡 Stop；反過來 `fw stop` 也能停下從這裡 Run 的圖 |
| 統計與 tap | 執行中點選 block，在右上的詳情面板查看各埠的速率與筆數並開關 tap；滑鼠停在連線上可看它的速率。連線變色表示丟過資料 |
| 設定參數 | 選取 `config://` 節點：它的詳情面板是這個檔案的表單，每個欄位附單位、範圍與說明。填入的值寫進檔案，**Default** 再把它拿掉。讀這個檔案的框正在執行時，值改送到執行中的框，在工具列的 **unsaved params** 清單 commit 之後才寫進檔案（[參數](../concepts/params.md#編輯器裡的表單)） |
| 崩潰紀錄 | 工具列的崩潰清單 |
| 設定 block | 選取它：詳情面板列出[圖檔](graph-file.md)中對這個 block 有意義的設定：`on_error` 與它的重啟、`threads`、device 的 `period` 與 `actuate`、`fw/Compare` 的 `op`。**Default** 把設定從檔案拿掉。不適用的變灰並寫出原因（例如在 group 裡，`period` 與 `threads` 由 group 決定） |
| 設定輸入 | 在同一個面板的 **Inputs**：佇列的深度與策略（[佇列](../concepts/algorithm-function.md#佇列)）、`max_wait`、`input_timeout`、actuator 的 `watchdog`、`fw/Gate` 與 `fw/Switch` 的 `init` |
| 設定連線 | 選取連線來源的 block。**To other boxes** 有每條連線的 `link` 與 QoS（[跨框連線](../concepts/boxes-ros.md#跨框連線)），**To files** 有寫入檔案的連線的 `queue` |
| 設定資源的共用、儲存與備份 | 選取資源：Details 面板列出 `policy` 到 `copy_on_open` 的每個選項，按 **Change…** 修改。需要先設定另一項的會變灰，滑鼠移上去寫出是哪一項；拿掉一項時，沒有它就沒有意義的也一併拿掉。`validate` 列出已建置的套件註冊的檔案檢查函式（[fw::File](../concepts/resources.md#fwfile)）。**Restore…** 列出它檔案的備份，選一個放回去 |
| 設定 ROS 的 topic 與 service | 選取 ROS 邊界 block：詳情面板列出它的 topic 或 service，`Change…` 改名稱，選項在名稱下面：topic 的 `stamp`、`reliability`、`depth`、`durability`；TF 輸出的 `/tf` 或 `/tf_static`；由外部呼叫的 service 的 `timeout` 與 `max_inflight`。和預設值相同的不寫進圖檔（[ROS topic](../concepts/boxes-ros.md#ros-topic)） |
| 使用 `/clock` 的時間 | 不選取任何東西時，**Details** 列寫著 `Graph`：打開它，勾選 `use_sim_time`。圖上有 mcap driver 時不能關掉 |
| 圖的核心數與 ROS 2 版本 | 不選取任何東西時，在同一個 **Details**：`cores`，`fw check` 以它比對圖的執行緒數；以及 `ros_distro` |
| 讓圖自己結束 | 不選取任何東西時，在同一個 **Details**：`mode`，`service`（執行到被停止為止）或 `job`（資料結束就結束；[離線評估與 job 模式](../concepts/recording.md#離線評估與-job-模式)） |
| 設定框 | 點它的外框：詳情面板有 `workers`、時間限制（例如 `stop_timeout`）、統計與 tap 的設定、`on_crash` 與它的重啟，以及 **Priority** 下的行程排程（[優先權與崩潰處理](../concepts/boxes-ros.md#優先權與崩潰處理)）。雙擊框標題列上的執行緒數（`2 threads`；空的框寫著 `workers`）也可以改 `workers` |
| 建置 | 工具列的 **Build**，或命令面板的 `fw: Build`：執行 `fw build`（對專案的套件執行 `colcon build`），輸出在 Output 的 fw build。建置成功時會跳出通知，直到手動關閉。第一次建置之前，畫布上方的提示列與 palette 也提供這個按鈕 |
| 匯出 launch 檔 | 命令面板的 `fw: Export the launch file` |
| 環境、skill 與文件 | Explorer 中 **fw Library** 的「…」選單，或命令面板：**Open the fw Documentation**、**Generate the Project's Documentation**（`fw docs`）、**Check the Environment**（`fw doctor`）、**Update the Claude Code Skill**（`fw skill --update`） |

畫布與文字是同一份檔案的兩種檢視，版面另存於 `<圖>.layout.json`，Real 與 Sim 各一份（Sim 的在 `sim` 一節，和 Real 相同時不寫），建議納入版本控制。執行中修改圖不會生效，畫布會提示目前執行的不是這份內容，需要重新 Run。block 的埠宣告在 C++ 原始碼中，不在圖檔裡：以 `Edit block…` 修改，重新建置後畫布才會改變。

`*.tree.yaml` 以樹分頁開啟，有兩種視圖並共用選取與復原：**控制視圖**顯示節點的階層，可從面板拖入節點、拖動以調整順序；**資料視圖**顯示鍵與埠之間的接線。每個修改都由 [`fw tree edit`](commands.md) 完成，在終端機呼叫它，結果相同。樹的介面可以完全在此編輯：

- 選取一個節點，點開右上角的 **Details** 列：它的每個埠是一個選單，列出樹的鍵（資源埠列出樹的 `resources:`），型別不合的變灰，滑鼠移上去寫出原因。`a constant` 改填一個常數（只有幾種值時以選單選擇：列舉的名稱、`true` 與 `false`），`new key…` 當場建立一個鍵並接上。
- 工具列的「+ input」「+ output」新增對外的輸入與輸出，「+ blackboard」新增樹自己的變數。節點已經用到、樹還沒有宣告的鍵列在選單上，選了就宣告它，型別和用它的埠相同；`a new key…` 則詢問名稱與型別。輸入接著詢問 `mode`。
- 在資料視圖選取一個鍵，點開 **Details** 列，修改它的名稱、型別、`mode`、佇列與初值，或變更它的角色（樹內的鍵、blackboard、輸入、輸出）。
- 未選取任何東西時，**Details** 列寫著 `tick and sync`，點開是這棵樹的 `tick` 與 `sync` 設定。
- 樹分頁面板的 `New block…` 建立新的 BT algorithm：選擇它的種類，在[區塊編輯器](#區塊編輯器)完成，建置後即出現在面板上。
- XML 的匯入與匯出分別在命令面板的 `fw: Import BehaviorTree.CPP XML...` 與樹分頁「…」選單的 `fw: Export as BehaviorTree.CPP XML`。

圖執行時，畫布與樹分頁都依狀態著色，tree block 的標題顯示根節點已經 RUNNING 的時間。

### 區塊編輯器

建立 block 與型別、修改既有的註冊，都在同一個頁面。它編輯的是一份 [spec](spec.md)，每次變更都交給 `fw spec check` 檢查，因此頁面上的選項、錯誤與預覽和命令列一致。

| 開啟的地方 | 得到 |
|---|---|
| 畫布面板的 `New block…` | 所選種類的新 block 或型別 |
| 樹分頁面板的 `New block…` | 新的 BT algorithm |
| robot 節點的 `New struct…` | 新的 `hardware` 結構，機器人的項目可以逐一或全部加入 |
| 檔案總管中 **fw Library** 各群組的 `New…` | 該群組的種類 |
| block 沒有原始碼時，右鍵的 `Create this block's source file` | 新的 block，埠依圖上的連線預先填好 |
| block 右鍵的 `Edit block…`；原始碼中註冊上方的 `Edit in fw Block Editor` | 既有的 block 或型別 |

- **左側是要建立的東西**：block 的輸入、輸出、資源、呼叫與服務，或結構的欄位，在此加入與移除。
- **右側編輯左側選取的那一項**：一個埠、一個 handler，或 block 本身（點它的標題）。結構的欄位直接在左側的表格編輯，右側只有表格放不下的設定。頁面窄的時候（例如和圖並排），這一塊移到 block 的下方。
- **建立之前可以換種類**：新的種類也有的（名稱、埠、欄位、說明）留著；不能有的列在頁面上方的 `Left out`，換回原來的種類就回來。
- **選項固定的都是選單**，較長的附搜尋列。型別選單列出 `fw types` 的型別，包含專案裡尚未建置的；`New type…` 當場建立一個，清單上沒有的以 `C++ type…` 寫出 C++ 名稱。
- **不能改的只以文字顯示**：型別 ID 一律是 `<套件>/<名稱>`，命名空間一律是套件的，檔案的位置由種類與名稱決定。
- **現在用不到的變灰**，旁邊寫原因：例如 `sync_exact` 勾選後的 `sync_slop`，或只有 `fw/File` 能選的 `read_write`。
- **`sync` 輸入用選單分組**：`sync` 輸入的 `sync group` 寫出它和哪些輸入配對；`A new group` 讓它自成一組，再把要和它配對的輸入加進去。每一組在 **Handlers** 有自己的一列，在那裡設定它的 `SYNC_EXACT` 或 `SYNC_SLOP`；`+ Handler` 為每一組提供 `sync_timeout`（[幾組 sync](../concepts/algorithm-class.md#幾組-sync)）。
- **不由其他 block 供應的輸入有標記**：參數（`params`，來自 `config://`）、機器人的硬體數值（`hardware`，來自 `robot://`）、座標轉換（`TF`，來自內建的 `tf_buffer`）。畫布上詳情面板的 **Inputs** 用同樣的標記。有 filesystem plugin 能讀出某個輸入的型別時，也寫出它的 `<前綴>://`。
- 下方（很寬的頁面上是 block 的旁邊）的 **Problems** 列出錯誤與警告，點一則即跳到它的欄位；**Preview** 是將寫出的檔案全文；**Build** 列出將補進 `CMakeLists.txt` 與 `package.xml` 的套件。

有錯誤時不能建立。只有警告時可以：那是還沒決定的部分，fw 寫成 `TODO_` 開頭的名稱，修改後才能編譯。`Create` 只寫檔，是 block 時再詢問是否建置；`Create & Build` 直接建置。從畫布建立的 block 建置成功後放進圖裡，ROS 邊界與 mcap driver 先詢問它們的綁定。

還沒建立（或還沒套用）的內容由編輯器保存在 VS Code 的工作區狀態，不寫進專案：

- **視窗重新載入，或 VS Code 當掉後再打開**：分頁帶著原來的內容回來，最多少掉最後一秒的修改。VS Code 來不及記下的分頁，編輯器下次啟動時（例如打開一張圖）詢問是否重新開啟，超過七天的則丟棄。
- **關掉這樣的分頁**：關掉之後立即詢問，`Keep Editing` 以原來的內容重新開啟，`Discard` 丟棄。
- **只重新啟動擴充功能**（`Restart Extensions`）：VS Code 留下的分頁不再有反應，關掉它們，編輯器會詢問是否重新開啟。

已經建立的 block，分頁回來時是它的 `Edit block…`；當時還沒放進圖裡的，建置後從左側面板拖進去。

#### Handlers 表

每一列是一個處理函式，附上 fw 寫出的簽名；每一欄是一個埠。

| 記號 | 意義 |
|---|---|
| `trig` | 這個埠啟動它 |
| `U` | 使用這個埠（`USES`）：`latest` 輸入、資源或呼叫埠 |
| `?` | 沒有值時也執行，參數寫成 `fw::Optional` |
| `E` | 可以送出（`EMITS`） |

由埠、週期或服務而來的 handler 隨它們出現與消失，沒有移除鈕；其他的（`ON_EOS`、生命週期等）以 `+ Handler` 加入，選單只列出還能加的。還沒有 handler 時，這裡寫出加入什麼會帶來一個；有錯誤而無法列出時，寫出要先修正錯誤。

algorithm 中自己出現的 handler 使用每個 `latest` 輸入與資源，也可以送出每個輸出，不需要的就取消勾選。改過一個 handler（記號或名稱）之後，再加的埠不會自動勾在那一列，要自己勾。沒有 handler 使用的埠會提示在表格下方。

名稱留空時由 fw 命名；algorithm 的 class 只有一個觸發來源時，沒有命名、也勾了全部埠的 handler 就是 `operator()`。

#### 型別離開框時

型別可以只是 C++ 結構。要跨框或錄製時才需要對應的 `.msg`（[資料型別](../concepts/types.md)），在 **Outside its box** 三選一：

| 選項 | fw 寫出 |
|---|---|
| Stays in its box | 只有結構與註冊 |
| Crosses boxes as a .msg | 標頭裡再加上 TypeAdapter：兩個方向的轉換函式，內容待填 |
| Stays in its box; a tap records it as a .msg | `types/<snake>.cpp` 裡的 `VIEW` 函式，由型別算出那個 `.msg`，內容待填 |

後兩項接著在下面的 **Message** 選單選那個 `.msg`；選了之前是錯誤。

#### 修改既有的 block

頁面讀出原始碼中的註冊，**Diff** 顯示每個檔案將變更的內容，按 `Apply` 才寫入。fw 只改寫變更的部分，處理函式的本體一律保留：

| 變更 | 結果 |
|---|---|
| 加入埠或 handler、改選項、埠改名（圖、樹檔與版面一併更新） | 自動完成 |
| 移除埠、`trigger` 與 `latest` 互換 | 註冊與簽名自動改寫；本體中仍用到它的地方要手動修改，頁面列出位置 |
| 種類、名稱、function 與 class 互換 | 在原始碼中修改，頁面只顯示 |

已安裝套件的 block、內建 block，以及 fw 讀不懂的註冊，以唯讀開啟並說明原因。

### 安裝

編輯器與 viewer 在新專案的 Dev Container 中已經安裝。本機（以 Remote SSH 工作時是那台主機）只裝 fw-host：它的 `fw: New project…` 建立專案、管理本機的 fw 映像、改專案的 fw 版本。要在容器之外回放錄製檔時，另以 `code --install-extension` 在本機安裝 viewer；安裝、更新、確認與移除的指令見 [A0.2 擴充功能](../example/a0-start.md#a02-擴充功能)。
