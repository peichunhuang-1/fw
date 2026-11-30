# 附錄 F：介面改進計畫

> fw 框架計畫 · [目錄](README.md)

> 狀態：2026-11-14 提出並依討論改寫；第一、二批已實作（見 1.1），定案的規則在 §6「介面改進第一批」「介面改進第二批」（[06-milestones-m1-m8.md](06-milestones-m1-m8.md)）。其餘各項還沒有決定。
> 2026-11-30：§6 的 A7、A8 與 §1.1 的「`FW_COW_TYPE` 與 `fw_save` / `fw_load` 不產生」推翻；§4.2 的每一列列入 [block 編輯器計畫](../2026-11-30-plan-block-editor.md) 的第一階段，New block 的問答由 block 編輯器取代。
> 來源：撰寫教學「以介面建立專案」一章時（當時為 `fw/docs/tutorial.md` 第 3 章，2026-11-15 起是 `fw/docs/example/` 的範例教學），以使用者的角度把 `ekf_nav` 從空資料夾做到可執行，途中遇到的不便；之後對照 `fw/editor`、`fw/viewer` 的程式逐項核對。
> 本附錄原為獨立的 `fw-ui-improvement-plan.md`，2026-11-20 併入框架計畫。這裡只記介面的缺口與建議，定案後的規則要寫回 §4.9（[04-09-editor.md](04-09-editor.md)）。

## 1. 目標與範圍

教學的原則是「**架構與資料流在介面上決定，函式的細節才寫成程式碼**」。現有的功能大致已經夠用，本計畫**不改變流程，也不加新的畫面**，只做三件事：

1. **遮擋與誤觸**（第 3 節）：已有的功能在操作時被蓋住、落錯位置或看不出能不能按。
2. **樣板生成**（第 4 節）：參數結構、參數檔、資源型別這些現在要從空白檔案手寫的東西，改成由問答產生可以編譯的樣板，讓框架在寫任何函式之前就能先搭起來。
3. **回放的直觀性**（第 5 節）：viewer 開啟 session 之後，更快看到資料。

已經決定不做的在第 6 節。

編號沿用第一版（A、B、C），新增的項目編 D。每一項的「位置」是讀程式確認過的檔案與行為，不是推測。

### 1.1 各項的狀態（2026-11-15）

| 狀態 | 項目 |
|---|---|
| 已實作 | 第 1 層：B11、D1、B5、B16、B8、B1、B3、B7、B17′，B12 只做「綁定後再 Fit」。第 2 層：D6（採 4.1 的甲，直接修改並列出改了什麼）、A3（含第一次建置的環境）、D2、B4，B6 隨 D6 解決；第二批（2026-11-15）：A4、A5、B2、D3、C5。第 3 層：B19、D4、B15（只做執行中的 Live）、C1、C2、C3 |
| 撤回 | C4、C7：讀程式與測試後確認是刻意的行為（刪除後留下 `resources: {}` 有測試固定；樹節點的 `name` 一律寫出是 K6 的規則）。B12 的「窄分頁預設收合 Keys」：既有測試依賴它預設展開，而且它本來就能收合 |
| 決定先不做 | D5（無行為樹的 session 如何步進：要新增「選定一條軌道」的狀態）；B15 的另一半（停止後連到 session，即 U2：要先確認 Run 是否知道自己錄到哪個 session）|
| 與原提案不同 | A5 不問「是否作為資源」：已註冊的型別直接就能當資源，`FW_COW_TYPE` 與 `fw_save` / `fw_load` 是另外的選配，不產生（2026-11-30 推翻：產生，見 [block 編輯器計畫](../2026-11-30-plan-block-editor.md) Q2）。B2 的來源是 `params/`、`types/` 下標頭檔的文字，不是 manifest（還沒建置的東西不在 manifest 裡）。C5 只搬執行時的檔案，明確匯出的仍在圖旁 |
| 待確認，未做 | B9、B20、C6：要先用真的滑鼠重現 |
| 單獨評估 | B10（自動排版）、B13（Data 視圖的重疊，要先看排版的程式） |

## 2. 這次怎麼試的

- 環境：macOS 上的 VS Code，獨立的 profile，只裝 Dev Containers、`fw-editor.vsix`、`fw-viewer.vsix`；映像 `fw-humble:0.1.0`（2026-11-13 建置，不含 11-14 的兩個 commit）。
- 操作方式：以 DevMotion（`npx @devmotion/cli record`）的腳本經 Playwright 驅動 VS Code，每一步截圖。**滑鼠的拖放與點擊是腳本送出的事件，不是真人的手**；標「待確認」的項目可能是腳本瞄準的問題，要用真的滑鼠再試一次。
- 走過的流程：`fw: New project` → Reopen in Container → 終端機建置 → 執行範例圖 → `New block…` 建 `imu_sim`（driver）與 `Ekf`（algorithm）→ `fw: New empty graph` → 在畫布上加入 4 個框、19 個 block、2 個資源、37 條連線（含 11 個 URI）→ 文字模式補選項 → Run → 詳情面板 → 樹分頁（Control、Data、綁定執行中的實例）→ fw recordings 開 session 與 Live。
- 第二輪補做：在既有的 URI 上接第二個埠、`Replace block...`、`Build now` 與自動放置、參數面板的 Commit / Discard、崩潰清單、樹分頁的拖放與 `+ input` / `+ output`、Data 視圖的拉線與鍵面板、viewer 的 Panels（訊息、曲線、3D）與 Save layout、`Open tree`。
- 仍然沒有走到的：viewer 的影像面板、面板的拖動排序與 Restore project layout、樹分頁的 `New block…`（BT leaf）、`Create this block's source file`、`Export as BehaviorTree.CPP XML`。

結果：圖的**結構**可以完全不寫 YAML 就完成；**選項**與**參數、型別的定義**要回到文字。

### 2.1 讀程式之後撤回或改寫的項目

第一版有幾項是只看畫面下的結論，對照程式後不成立：

| 編號 | 第一版的說法 | 實際 |
|---|---|---|
| B11 | 詳情面板固定在右上角 | 面板錨定在**右下角**（`main.tsx` 的 `Panel position="bottom-right"`，高度上限 420px）。畫布矮於約 470px（下方開著終端機）時才會頂到右上角的工具列。問題存在，原因不同，見第 3 節 |
| B12 | Keys 面板不能收合 | 可以：`Keys ▸` 按鈕，狀態會記住（`tree.tsx` 的 `KeyTable`）。面板是並排而不是浮在樹上面，樹是被擠窄而不是被蓋住 |
| B17 | Commit / Discard 預設不勾是不便 | 是刻意的設計（`ParamsPanel` 的註解：提交會改檔案、放棄會改執行中的值，所以不自動勾選）。**撤回**，只留一個小建議 |
| B18 | `Replace block...` 把不能替換的排在前面 | 程式本來就把可替換的排在前面（`block_ports.ts` 的 `replaceCandidates`）。我看到的第一屏都不可選，是因為 `gps` 可替換的只有少數幾筆。**撤回** |
| B9 | 沒有標亮目標框 | 在畫布內拖動節點時有標亮（`dropBox`）；**從面板拖進來時沒有**。範圍縮小 |
| C6 | 第一次開圖不 Fit | 程式有 `fitView`，manifest 第一次載入後也會再 Fit 一次。改列「待確認」 |

## 3. 第 1 層：遮擋與誤觸

都是小改，互不相依。

| 編號 | 現象 | 位置 | 建議 |
|---|---|---|---|
| B11 | 畫布矮的時候，詳情面板往上頂到工具列，`Running`、Stop 之外的按鈕被蓋住 | `webview/main.tsx` 的 `Details`（右下）與 `.toolbar`（右上）在同一欄；`style.css` 的 `.details { max-height: 420px }` | 面板的高度上限改為「畫布高度減去工具列」；或面板改錨定左下 |
| D1 | 工具列折成多行時，問題、崩潰、參數三個清單固定從 `top: 30px` 展開，蓋住工具列的第二行以後 | `style.css` 的 `.problem-list` | 清單接在工具列的下緣，不寫死 30px |
| B5 | 問答產生的檔案每次都開在「旁邊」，連續建幾個 block 之後累積成三個編輯群組，畫布被擠窄、工具列折成五行 | `graph_editor.ts` 的 `openFile` 用 `ViewColumn.Beside` | 已經有旁邊的群組時重用它 |
| B12 | 樹分頁綁定執行中的實例後，設定面板（300px）與 Keys 表並排在右，樹只剩窄帶 | `tree.tsx` 的 `App`：沒有選取時固定顯示 `TreeSettingsPanel` | 分頁窄於某個寬度時 Keys 預設收合；綁定之後 Fit 一次 |
| B13 | Data 視圖中，樹輸入的鍵卡片與第一個 leaf 卡片重疊 | `tree_layout.ts` | 鍵的欄位依卡片實際寬度排版 |
| B9 | 從面板把 block 拖進畫布時，放開之前看不出會落進哪個框；兩個框重疊時落進檔案中排在前面的那個。**待確認**（腳本以元素中心為落點） | `main.tsx` 的 `onDragOver` 只設定游標；`boxAt` 取第一個符合的框 | `onDragOver` 也設定 `dropBox`，沿用既有的標亮 |
| B16 | 放在框外時問「新框的名稱」，輸入既有的框名被拒絕（`there is a box 'io' already`），block 沒有放上畫布。`Build now` 的自動放置也走這裡 | `graph_editor.ts` 的 `addFromPalette` | 這一題改成選單：既有的框，加上「新的框…」 |
| B8 | URI 節點畫了端點卻不能拉線（`isConnectable={false}`，屬於設計），拖了沒有反應也沒有提示。同一個 URI 接第二個埠要再做一次 `Connect a URI...` 並重打相同的 URI | `main.tsx` 的 `Uri`；`graph_editor.ts` 的 `connectUri` | `Connect a URI...` 的輸入改成清單：圖上已有的 URI，加上「新的 URI…」。端點保持不可拉線，但加上 tooltip 說明做法 |
| B1 | 型別清單裡輸入一個不在清單內的型別 ID，顯示「0 Results」，Enter 沒有反應；「Other…」只在過濾欄是空的時候看得到 | `block_ui.ts` 的 `pickTypeRow` | 「Other…」設為 `alwaysShow`，並把已輸入的文字帶進下一步 |
| B3 | `fw: New empty graph` 用存檔對話框，在容器內會自行補副檔名：輸入 `nav` 得到 `nav.yaml.graph.yaml` | `graph_editor.ts` 的 `newGraph` 用 `showSaveDialog` | 改成只問名稱的輸入框，檔案固定放在 `graphs/`，與新增樹的做法一致（`newTree`）|
| B7 | 拖進來的節點叫 `imu_sim_1`，每一個都要再雙擊改名 | `main.tsx` 的 `Name` 已有編輯狀態 | 新節點放下後直接進入改名狀態，Enter 接受預設值 |
| B17′ | 參數面板的 Commit / Discard 在勾選前是停用的，沒有說明原因 | `ParamsPanel` | 停用時的 tooltip 寫「先勾選要處理的群組」。預設不勾維持不變 |
| B20 | 樹分頁把節點拖到畫布邊緣會自動平移，放開後整棵樹在視野之外。**待確認**（腳本在邊緣停了約一秒） | `tree.tsx` 的 `ControlView` | 拖動節點時關閉自動平移（React Flow 的 `autoPanOnNodeDrag`）|
| B10 | Auto layout 把每個框排成橫帶往下堆，19 個 block 的圖很瘦高，Fit 之後字小到讀不出來 | `graph_model.ts` 的自動排版 | 框與框依資料流方向由左往右排；URI 節點靠近它所接的 block。這一項比其他項大，可以單獨評估 |
| C4 | 把框裡最後一個資源移走之後留下 `resources: {}` | `graph_edits.ts` 的 `moveToBox` | 空的就移除 |
| C6 | 第一次開圖時範例圖偏在右下角。**待確認** | — | 先重現再說 |
| C7 | 從樹分頁的面板拖入節點，寫入 `- AlwaysSuccess: { name: AlwaysSuccess }`，`name` 是多餘的 | `tree_edits.ts` | 名稱與種類相同時不寫 `name` |

## 4. 第 2 層：樣板生成

原則：**只產生樣板，不引入草稿狀態**。產生的檔案與 `fw scaffold` 現在的做法一致：資訊足夠時可以直接編譯，不夠時故意寫成編譯不過（`TODO_`）。畫布上仍然只放已經建置的東西。

| 編號 | 內容 | 現況與依據 | 做法 |
|---|---|---|---|
| D2 | **參數檔樣板**：由參數結構產生 `config/<name>.yaml` | manifest 已經輸出每個參數結構的欄位、預設值、範圍與說明（`src/manifest.cpp` 的 `params`，註解寫明是給編輯器用的），但 `editor/src/manifest.ts` 沒有讀它 | 在參數埠上接 `config://x.yaml` 而檔案不存在時（現在雙擊只回 `Config file not found`），提供「以預設值建立」：每個欄位一行，說明與範圍寫成註解 |
| A4 | **參數結構樣板**：問答產生 `params/<name>.hpp` | `New block…` 可以選參數的型別，但那個型別必須先手寫出來 | `fw scaffold` 加一種 `--kind params`，逐一給欄位的名稱、型別、預設值；`New block…` 的種類加「parameters」。產生後接 D2 就有對應的 YAML |
| A5 | **資源與資料型別樣板**：問答產生 `types/<name>.hpp` | 自訂型別（`FW_REGISTER_TYPE`）與可作為資源的型別都要手寫 | `fw scaffold --kind type`：struct、註冊；問一題「是否作為資源」決定要不要加寫入時複製的那一段。欄位留給使用者填 |
| B2 | 專案自己的參數結構與還沒被用到的型別不在型別清單裡，所以要走「Other…」，骨架因此是 `TODO_`，也不會出現 `Build now` | `fw types` 只列已建置的 block 用到的型別 | `fw types` 加列 manifest 的 `params` 與 `types/` 下已註冊的型別。A4、A5 產生的東西下一步就選得到 |
| D3 | **ROS 邊界的必填選項**：`ros:` block 一放上畫布就有錯誤（缺 `topics`、`service`），在介面內消不掉 | `addFromPalette` 對 `fw/File` 資源已經有「放下時問必填項」的做法（問檔案的 URI）| 放下 `ros:` block 時同樣問它的 topic 或 service 名稱，寫進同一行。只問必填的 |
| A3 | **Build 按鈕**：新專案開圖只看到 `build the project first (colcon build)`；改完 C++ 也只能回終端機 | `Build now` 的建置流程已經寫好（`block_ui.ts` 的 `offerBuild`），只在問答結尾出現一次 | 工具列加 Build，上述橫幅加同一個動作，共用這段程式 |
| B4 | algorithm 的問答沒有「Add parameters」，要當成一般輸入加入再選 `latest` | `new_block.ts` 的 `askNewBlock` 只給 driver 這個選項 | algorithm 也提供 |
| D6 | **相依的同步**：產生的檔案用到 ROS 訊息型別時，`CMakeLists.txt` 與 `package.xml` 沒有跟著更新。`fw new` 的專案是 `fw_add_blocks()`、沒有任何 `find_package`，所以第一個用到 `geometry_msgs` 的 block 按 `Build now` 一定編譯不過；`package.xml` 缺 `<depend>` 不影響這台機器的編譯，但 `rosdep` 與別人的機器會缺套件 | `fw scaffold` 已經知道需要哪些套件（`tools/fw.cpp` 的 `ros_needs`），但只把它寫成檔案開頭的註解，編輯器再把註解轉成通知（`block_ui.ts` 的 `offerBuild`）。原始檔本身不必登記：`fw_add_blocks` 以 `CONFIGURE_DEPENDS` 掃描資料夾 | 見 4.1 |
| B6 | 骨架開頭的 CMake 提示不看專案現況：已經有的套件仍然提示；專案自己的訊息給了錯的寫法 | `fw scaffold` | 併入 D6：做了 D6 之後提示只剩「改不了的部分」 |

### 4.1 D6 的做法（已定：甲，直接修改）

本節所有的樣板（block、參數結構、型別）都會遇到，所以要先定。兩種做法：

**甲、`fw scaffold` 自己改兩個檔案（建議）。** 寫完原始檔之後：

- `CMakeLists.txt`：缺的 `find_package(<pkg> REQUIRED)` 加在最後一個 `find_package` 之後；`fw_add_blocks(...)` 的 `LIBRARIES` 補上缺的 `fw::ros`、`fw::image`、`${<pkg>_TARGETS}`。
- `package.xml`：缺的 `<depend><pkg></depend>` 加在最後一個 `<depend>` 之後。
- 只加缺的，已經有的不動，所以重複執行結果相同；每改一行印一行（`fw scaffold: CMakeLists.txt: added find_package(geometry_msgs REQUIRED)`），編輯器把這些行顯示在通知裡。
- **認不出來就不改**：`fw_add_blocks(` 不是直接寫在檔案裡（被包進巨集、改成變數）、或型別屬於專案自己的訊息而 `rosidl_generate_interfaces` 還沒有設定時，維持現在的做法，只提示要補什麼，`Build now` 也不出現。
- 邏輯只放在 `fw scaffold`，命令列與編輯器走同一條路。

**乙、相依只寫在 `package.xml`。** `fw_add_blocks` 加一個選項，讀 `package.xml` 的 `<depend>`，逐一 `find_package` 並連結它的 `_TARGETS`（ament 的 `ament_auto_find_build_dependencies` 是同樣的想法）。`fw scaffold` 只需要改 `package.xml`，`CMakeLists.txt` 從此不必動。缺點是改到建置的行為，既有專案要選擇是否改用，而且 `CMakeLists.txt` 不再看得出連結了什麼。

定案：採甲，直接修改並列出改了什麼。這取代了 M6 / M8 補充當時「不自動改 `CMakeLists.txt` / `package.xml`」的決定。實作與原提案有一處不同：認不出來時通知仍然提供 `Build now`（連同「Open CMakeLists.txt」），沿用原本的行為，因為相依可能已經以別的寫法存在。

做完這一層，從空專案到「圖能通過 `fw check`、能建置、能執行」的過程中，要手寫的只剩型別的欄位與函式的內容。

### 4.2 還要從空檔開始手寫的（2026-11-30 盤點）

上面說「要手寫的只剩型別的欄位與函式的內容」，對參數、型別與一般的 block 成立；下列幾種仍然沒有指令或介面可以產生，要開一個空檔從零寫（使用者問「是否有指令還不能覆蓋的部分」時，對照註冊巨集、範例專案與教學查出）。指令的形式都還沒定，待使用者決定要補哪些。

> 2026-11-30：使用者決定全部補上，列入 [block 編輯器計畫](../2026-11-30-plan-block-editor.md) 的第一階段（Q2）；下表 `fw_save` / `fw_load` 那一列的「不產生」也推翻。

| 要手寫的 | 範例與教學 | 註 |
|---|---|---|
| ROS 邊界的 block：`FW_REGISTER_ROS_INPUT` / `ROS_OUTPUT` / `TF_OUTPUT` / `ROS_SERVICE_IN` / `ROS_SERVICE_OUT`，連同 `CMakeLists.txt` 與 `package.xml` 的相依 | `algorithms/io/nav_ros.cpp`，第 5 步寫「`New block…` 沒有 ROS 邊界這個種類，因此此檔案以手寫完成」 | D3 只處理放上畫布後的 topic、service |
| 專案自己的 `.msg`，連同 `CMakeLists.txt` 的 `rosidl_generate_interfaces` 與 `package.xml` | `msg/EkfStatus.msg`，第 4 步「介面沒有對應的操作，此部分全部手寫」 | |
| mcap 回放的 driver：`FW_REGISTER_MCAP_DRIVER` | `drivers/sense_bag/sense_bag.cpp`，第 10 步 | 只宣告埠與型別 |
| 有容器或其他型別欄位的型別：`--kind type` 只有 bool、int、double、string | `Scan`（第 6 步）、`PoseGraph`（第 7 步） | 可以先 scaffold 再改欄位，教學是整個手寫 |
| 型別的 `fw_save` / `fw_load`（`.cpp`）與 `FW_COW_TYPE` | `types/pose_graph.cpp`、`types/grid.hpp`、`grid.cpp` | 1.1 已定「另外的選配，不產生」 |
| 檔案系統 plugin：`FW_REGISTER_FS_PLUGIN`（固定的資料夾 `filesystem/plugins/`） | 範例與教學沒有 | |
| `FW_ENUM`、`FW_TILE_TYPE`、`FW_REGISTER_FILE_VALIDATOR` | 範例與教學沒有 | |

robot.yaml 屬於機器人的 repo，不在 fw 的範圍。已經有入口、不必手寫的：各種 block、`--kind params|type|hardware|adapter`、圖檔（`fw: New empty graph`）、樹檔（New block 的 tree）、參數檔（雙擊 URI 以預設值建立）、群組、`robots:`。

**仍然要在文字模式處理的**（本計畫不處理）：框的 `workers`、`tap_record`、`on_crash` 等選填選項，資源的 `policy`、`store` 等，圖的 `cores`、`taps:`。它們都有預設值，不填也能執行。日後要做的話，樹分頁的設定面板（`tree.tsx` 的 `Field`、`Choose`）是現成的做法。

## 5. 第 3 層：回放的直觀性

viewer 已經有的：每個行為樹 block 一條軌道（啟動區段、tick 密度、資料缺口、root 完成的標記），其他 channel 各一條密度軌道；逐 tick 與逐 root 完成的步進、鍵盤 ←→ 與空白鍵；曲線上點一下就跳到那個時間、拖曳縮放且所有曲線共用範圍；`Open tree` 讓樹分頁跟著游標。以下只補「打開之後不知道要做什麼」的部分。

| 編號 | 現象 | 位置 | 建議 |
|---|---|---|---|
| B19 | 游標在起點時訊息面板只寫 `nothing recorded by the cursor`，沒有任何欄位，也就沒有 `plot` 按鈕，看起來像這個 topic 不能畫曲線 | `viewer/webview/panels.tsx` 的 `MessagePanel` | 這個狀態下加一個「跳到第一筆（+x.xxx s）」的按鈕；channel 的起始時間頁面已經有（`ChannelView.start`）|
| D4 | 沒有存過版面的 session 打開後，時間軸下面只有一列 `Panels` 工具列；要先在下拉選單選 topic 再按種類 | `panels.tsx` 的 `PanelArea` | 時間軸上 channel 軌道的名稱可以點，點了就開該 topic 的面板（種類取 `kindsFor` 的第一個）。沒有任何面板時在該區顯示一行提示 |
| D5 | 沒有行為樹的 session 不能步進：`◀ tick`、`tick ▶` 只跟著行為樹 block，沒有 block 時是停用的。讀程式得知，未實際操作 | `viewer/webview/main.tsx` 的 `controls` | 步進的對象可以選一個 channel，逐筆訊息前進 |
| B15 | Run 之後要到 fw recordings 裡找最新的一筆，才知道這次錄到哪裡（即 §8 的 U2）| 編輯器的工具列；viewer 已有 `fw.viewer.openLive` 命令 | 工具列的 `Running` 旁放「Live」，以這張圖呼叫該命令。停止後的 session 連結依 U2 的結論 |
| C1 | 軌道名稱欄固定 190px，多個檔案時名稱後面還接檔名，疊到時間軸上 | `main.tsx` 的 `LABEL`、`channelLane` | 超出的部分截斷；完整名稱與檔名本來就在 tooltip |
| C2 | 開啟還在錄的 session 時，每個檔案一行警示色的 `read up to where it is cut off`，預期中的狀況卻像錯誤 | `main.tsx` 的 `init.errors` | 未完成的檔案合併成一行「還在錄製」|
| C3 | 樹狀態列在第一個 tick 顯示 `+-0.000 s` | `main.tsx` 的 `StateTable`：正號是寫死的 | 負值不加正號 |
| B14 | 執行時終端機先被載入警示洗版（即 §8 的 U1）| — | 同 U1 |
| C5 | Run 在 `graphs/` 產生 `<圖名>.launch.py` 與 `__pycache__/`，夾在圖檔之間 | `fw launch` 的預設輸出位置 | 寫到 `.fw/` 下 |

**待查**：崩潰與重啟在時間軸上有沒有標記。行為樹的軌道以「啟動區段」表示重啟，其他 channel 的軌道沒有；要先確認錄製檔裡有沒有這個資訊，再決定要不要提。

## 6. 不做的

| 項目 | 原因 |
|---|---|
| 草稿 block（先在畫布上放還不存在的 block）| 草稿可能根本編譯不過，多一種狀態要管理。以第 4 節的樣板代替 |
| 在畫布上回放 | 改動大；現有的 viewer 與 `Open tree` 已經夠用 |
| A6：在詳情面板直接改參數值 | 現有的 `fw params set` 加上參數面板的 Commit / Discard 可用 |
| A7：`New block…` 表達 timer、service、佇列設定、`ON_CONFIGURE` 等 | 屬於函式細節的一側，改註冊巨集即可。**2026-11-30 推翻**：所有子句都由 block 編輯器表達（[計畫](../2026-11-30-plan-block-editor.md) Q2） |
| A8：對已存在的 block 加埠 | 要改寫使用者的原始碼，風險高。**2026-11-30 推翻**：2b 修改既有的 block，風險的對策見[計畫](../2026-11-30-plan-block-editor.md) BE7 |
| A1 的選填選項、A2 的 `taps:` 寫入圖檔 | 見第 4 節末段：有預設值，不擋路 |

## 7. 建議的順序

1. **第 1 層的 B11、D1、B5、B16、B8、B1、B3**：都在第一次使用的路徑上，各自只動一個函式或一條樣式。
2. **第 2 層的 D6、A3、D3、B2**：D6 先做，其他樣板都靠它才能「產生後直接建置」。做完之後，一張新圖不離開介面就能通過 `fw check` 並執行。
3. **第 2 層的 D2、A4、A5**：樣板。D2 最小（資料已經在 manifest 裡），先做。
4. **第 3 層的 B19、D4、B15**。
5. 其餘隨手處理；B10（自動排版）單獨評估；B9、B20、C6 先用真的滑鼠確認。

每一項動工前照 §0.5（[README.md](README.md)）的方式進行：先列出要定的規則，定案後寫入 §4.9，再實作。

## 8. 教學截圖的重製

範例教學（`fw/docs/example/`）的圖（`fw/docs/img/ui-*.png` 17 張、`ui-*.gif` 3 段）是上述腳本操作時截下、錄下的。介面改動後要重截；腳本與說明在 `fw/docs/tours/`。
