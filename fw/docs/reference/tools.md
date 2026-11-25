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
fw scaffold wheels --kind effector --input cmd=geometry_msgs/msg/Twist --input params=demo::WheelParams:latest \
    --emergency estop=std_msgs/msg/Bool --watchdog cmd=200ms --resource bus=demo/SerialBus:write
fw scaffold encoder --kind sampler --output joints=demo/Joints --resource bus=demo/SerialBus:write --period 2ms
```

埠寫作 `<埠>=<型別 ID>[:<角色>]`。`--input` 的角色是 `trigger`、`latest` 或 `sync`，`--resource` 的角色是 `read` 或 `write`。`--kind` 可以是 `algorithm`、`driver`、`effector`、`sampler`、`bt_action`、`bt_stateful` 或 `bt_condition`。有多個觸發來源時必須加上 `--class`，每個來源各得到一個處理函式。

effector（寫在 `effectors/<名稱>/`）一律是 class：每個不是 `latest` 的 `--input` 是一個命令，各得到一個 `ON` 處理函式；`--emergency` 是緊急停止的輸入，`--watchdog <埠>=<時間>` 是命令埠的 `WATCHDOG`；`SAFE_STOP` 的函式留空待填。它沒有輸出，不接受 `--output`、`--period`、`--class`。sampler（寫在 `samplers/<名稱>/`）的輸入都是 `latest`，至少一個 `--output`；`--period` 是它在 group 外的 `PERIOD`，不給時由圖上的 `period:` 或 group 決定；`--class` 寫成 `ON_SAMPLE`（[Effector](../concepts/effector.md)、[控制迴圈](../concepts/control-loop.md)）。

骨架中無法判定之處會寫成以 `TODO_` 開頭的名稱，不修改就無法編譯；這是刻意的設計。型別與角色都交代清楚時，產生的檔案可以直接建置，只剩下處理函式內的 `// TODO:` 註解。檔案開頭的註解列出 `CMakeLists.txt` 與 `package.xml` 需要補上的相依套件。

可用的型別以 `fw types` 列出：fw 與 ROS 的型別、已建置的 block 用到的自訂型別，以及專案 `params/`、`types/` 下標頭檔宣告的型別（即使還沒有 block 使用，標示為 `<package> (not built)`）。寫在其他資料夾、尚未被已建置的 block 使用的型別不在其中，第一次使用時直接寫出型別 ID；專案自己的 `.msg` 寫成 `<package>/msg/<名稱>`。

參數結構與簡單的資料型別也可以由它產生：

```bash
fw scaffold FilterParams --kind params --field gain:double=0.5 --field window:int
fw scaffold Goal --kind type --field x:double=0 --field y:double=0
```

前者寫出 `params/filter_params.hpp` 與它的 `FW_PARAMS`，後者寫出 `types/goal.hpp` 與它的 `FW_REGISTER_TYPE`（型別 ID 為 `<package>/Goal`）；結構放在以 package 為名的命名空間。欄位的型別是 `bool`、`int`、`double` 或 `string`，其他型別請在檔案中自行補上。參數欄位未指定預設值時，參數檔必須提供該值。

## fw editor

本節是編輯器操作的對照表；完整的操作流程與畫面見[範例教學](../example/README.md)；編輯器依據什麼、執行中如何經 `fw_agent` 與各框連線，見[編輯器、統計與 fw_agent](../concepts/tools-agent.md)。

在容器內開啟 `*.graph.yaml` 時，預設以畫布顯示，右上角的按鈕可切換回文字。專案尚未建置時，畫布會提示先執行 `colcon build`。

| 目的 | 操作 |
|---|---|
| 加入 block | 從左側面板拖到畫布上。拖進框內即屬於該框；拖到框外時詢問新框的名稱 |
| 連線 | 從埠拖到埠。型別不符時當場拒絕 |
| 刪除、改名 | 選取後按 Delete；雙擊名稱改名，相關的連線一併更新 |
| 接上 URI | 在埠上按右鍵，選 `Connect a URI...` |
| 替換 block | 在 block 上按右鍵，選 `Replace block...` |
| 建立新 block | 面板的 `New block…`，依序回答種類、名稱、各埠的名稱與型別；完成後執行 `fw scaffold` 並開啟產生的檔案，可選擇立即建置。effector 另問緊急停止的輸入與各命令的 watchdog，sampler 另問預設週期 |
| 建立控制迴圈的 group | 選取 sampler 與其他成員，右鍵或工具列的 `New group`，回答名稱、週期與選填的設定；不能組成 group 時立即說明原因。group 在圖上收合成一個節點：拖曳它一起移動成員，把 block 拖到它上面即加入，點它開啟詳情面板，雙擊開啟只有成員的分頁，在那裡的詳情面板按 `Take out` 移出（[控制迴圈](../concepts/control-loop.md#在編輯器裡建立)） |
| 加入行為樹 | 面板的「tree」一組列出 `graphs/` 下的樹檔，拖入框內。雙擊 tree block 開啟樹分頁 |
| 檢視問題 | Problems 面板，或畫布右上角的問題清單 |
| 啟動與停止 | 工具列的 Run 與 Stop，輸出顯示於下方的終端 |
| 統計與 tap | 點選 block，在右下的詳情面板查看各埠的統計並開關 tap。連線變色表示丟過資料 |
| 參數與崩潰紀錄 | 工具列的參數面板與崩潰清單 |
| 匯出 launch 檔 | 命令面板的 `fw: Export the launch file` |

畫布與文字是同一份檔案的兩種檢視，版面另存於 `<圖>.layout.json`，建議納入版本控制。執行中修改圖不會生效，畫布會提示目前執行的不是這份內容，需要重新 Run。已存在的 block 不能在畫布上增減埠，因為那是修改 C++ 原始碼。

`*.tree.yaml` 以樹分頁開啟，有兩種視圖並共用選取與復原：**控制視圖**顯示節點的階層，可從面板拖入節點、拖動以調整順序；**資料視圖**顯示鍵與埠之間的接線。樹的介面可以完全在此編輯：

- 工具列的「+ input」「+ output」新增對外的輸入與輸出，依序詢問名稱、型別與 `mode`。
- 在資料視圖選取一個鍵，於詳情面板修改它的型別、`mode`、佇列、初值，或變更它的角色（樹內的鍵、blackboard、輸入、輸出）。
- 未選取任何東西時，詳情面板顯示 `tick` 與 `sync` 的設定。
- 樹分頁面板的 `New block…` 建立新的 BT algorithm。
- XML 的匯入與匯出分別在命令面板的 `fw: Import BehaviorTree.CPP XML...` 與樹分頁「…」選單的 `fw: Export as BehaviorTree.CPP XML`。

圖執行時，畫布與樹分頁都依狀態著色，tree block 的標題顯示根節點已經 RUNNING 的時間。

兩個擴充功能在新專案的 Dev Container 中已經安裝。在容器之外使用時（例如只在本機回放錄製檔），以 `code --install-extension` 安裝；安裝、更新、確認與移除的指令見 [準備環境](../example/01-setup.md)「安裝擴充功能」。
