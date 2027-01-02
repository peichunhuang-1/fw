# 小修與文件整理計畫（手把之前）

> 狀態：2026-12-26 建立。**第 1 節都已實作，除了 S37（`validate`、`copy_on_open` 隨教學做，其餘移出）與移出的 S1、S3**：S2、S4–S13 已合併；S24、S27、S30（fw 這邊）、S33(a)、S34、S35 在 C++ 的 PR #57（2027-01-02 合併）；S14–S23、S25、S26、S28、S29、S30（編輯器這邊）、S31、S32、S36 在編輯器的 PR #58（2027-01-02 合併）。**第 3 節的教學也寫好了（2027-01-02）**：十章都已改寫、圖已重拍；範例專案（T0，PR #65）與 S37 的兩項（PR #64）都已合併。做教學時查到的 S38–S46 在 PR #66（2027-01-02 合併），教學也照新畫面改好了；S37 移出的部分在 PR #67（2027-01-03 合併）。剩下第 2 節的文件重整，以及把教學搬進 `fw/docs/`。排在 [2026-12-20 中長期計畫](2026-12-20-plan-roadmap.md) 的第 2.5 組之後、第 3 組（手把與學習類 block）之前。
>
> 來源：使用者逐頁檢閱中文文件（`fw/docs/`）並全功能實測 `fw` 時記錄的缺口、易用性小修與文件重整項目。中文文件定案後，依規範逐頁同步英文版（`fw/docs/en/`）。

## 1. 框架與編輯器小修

> **順序（2026-12-30 定，2027-01-01 分成三個 PR）**：①S5 單獨一個（它擋的是之後每個 PR 的 CI）；②S2、S4、S6–S13；③S14 之後的各列。「**完成**」寫的是做成的樣子，和原先的說明不同時以它為準。

| # | 來源頁 | 項目 | 說明 |
|---|---|---|---|
| S1 | `concepts/basics.md` | （移出）單一 block 多組 `sync` | 2026-12-30 移到 [多組 sync 與例外次數查詢](2026-12-30-plan-sync-groups-and-exception-count.md) §1：要改 ABI，不是小修 |
| S2 | `concepts/basics.md` | `fw editor` UI 支援切換 `use_sim_time` | 目前 `fw editor` 僅在加入 mcap driver 時自動寫入 `use_sim_time: true`，畫布／圖層級細節面板沒有開關可手動切換 `use_sim_time`。在編輯器圖屬性面板補上切換開關。 **完成（2027-01-01）**：什麼都沒選取時，右上角的 **Details** 列就是圖的設定（寫著 `Graph`），`use_sim_time` 在那裡勾；有 mcap driver 時不能關，並寫出是哪個 block 要它；子圖檔沒有這一列（時間由放它的圖決定）。 |
| S3 | `concepts/basics.md` | （移出）`fw::Context` 查詢例外次數 | 2026-12-30 移到 [多組 sync 與例外次數查詢](2026-12-30-plan-sync-groups-and-exception-count.md) §2：`Context` 加虛擬函式會改 vtable，只能進 minor 版本 |
| S4 | `concepts/algorithm-function.md` | `fw editor` 圖編輯器支援實例 `queue:` 覆寫 | 目前 **Block 編輯器（New Block / Spec Editor）** 與行為樹編輯器可在介面設定 `queue`（depth / policy），但**圖編輯器**的實例詳情面板無法覆寫個別實例的 `queue:`（只能手改 `.graph.yaml`）。在圖編輯器詳情面板補上實例 `queue` 覆寫介面。 **完成（2027-01-01）**：實例的 Details 有 **Inputs**，列出每個 trigger、sync 輸入的佇列與它從哪裡來（圖、block 的 `QUEUE`、上游的 `STREAM(n)`、預設）；改了就寫 `queue:`，**Default** 移除它。規則與 fw 用同一組 fixture 檢查（`tests/fixtures/rules/queues.yaml`）。 |
| S5 | CI（#52、#53，2026-12-30） | ROS base image 映像到 ghcr.io | Dockerfile 一改，fw-dev image 的 hash 就變，推上 main 前每個 PR 的 C++ 與 .deb job 都要自己 build，build 前由 `fw/docker/ros_image.sh` 從 public.ecr.aws 匿名拉 `ros:humble-ros-base`。#52、#53 連續被拒（`toomanyrequests: Data limit exceeded`，不是以前的 `Rate exceeded`，疑為匿名流量配額；GitHub runner 共用 IP，重試幾分鐘多半無效）。做法：base image 映像一份到自己的 ghcr.io（CI 以 `GITHUB_TOKEN` 登入，push 到 main 時更新），`ros_image.sh` 先拉 ghcr、拉不到再退回 ECR，取回後 tag 成 `Dockerfile.base` 的 `FROM` 名稱。要一併確認 arm64 與 `build_base.sh`、`test_all.sh` 的用法。 **完成（2027-01-01，分支 `ci/ros-image-mirror`）**：`ci.yml` 的 `ros-mirror` job 以 digest 把所有架構原樣複製到 ghcr 的 `ros` package；`ros_image.sh` 先用本機已有的、再拉 ghcr、最後才退回 ECR。第一次要在 GitHub 上跑一次，並把 package 設成公開（RELEASING.md）。 |

### New Block 試用紀錄（2026-12-30，使用者從零試用 algorithm；教學草稿在 `~/Desktop/code/tutorial`）

> **每列修完時**：教學（`~/Desktop/code/tutorial`，使用者自己的 git）裡對應的提醒要一起刪掉或改寫，否則教學描述的是已經不存在的畫面；截圖若拍到被修掉的現象也要重拍。下表是目前的對應，之後新增的列若教學也有對應提醒，加進此表。
>
> | 列 | 教學位置 | 狀態 |
> |---|---|---|
> | S2 | 05 §5 ⚠️（use_sim_time 由編輯器加） | 已改寫 |
> | S4 | 02 §4.1 queue（圖上的實例可以另設） | 已改寫 |
> | S6 | 02 §3、§6、§7 的圖與文字（一開始沒有 handler；只有一個來源時是 `operator()`；新資源自動勾 U）、03 §7（移除輸出時 `read` 立刻消失） | 已改寫、圖已重拍 |
> | S7 | 沒有寫到 | — |
> | S8 | 02 §10 ℹ️（名稱怎麼回到 `operator()`） | 已改寫 |
> | S9 | 02 §1 ℹ️（reload 與關分頁） | 已改寫 |
> | S10 | 02 §5.2（三種標記的表、圖 `params_input.png`） | 已改寫、加圖 |
> | S11 | 02 §6 內文（sync_exact 時 slop 變灰） | 已改寫 |
> | S12 | 02 §7.1 內文、圖 `resource_access_menu.png`、`resource_file_access_menu.png` | 已改寫、圖已重拍 |
> | S13 | 02 §4.1 queue、圖 `trigger_input_editor.png`、`add_two_trigger.png`、`actuator_watchdog.png` | 已改寫、圖已重拍 |
> | S14 | 07 §7 📝（說明列了 trigger、sync） | 已刪除、圖已重拍 |
> | S15 | 07 §10 ⚠️（切 bt_condition 默默丟輸出） | 已改寫、圖已重拍 |
> | S16 | 07 §14 ⚠️ 與 💡（「renaming」訊息、改走 Data 視圖） | 07 §11–§17 已改寫、圖已重拍，不再用到的已刪 |
> | S17 | 08 §9 📝（忽略 No handlers known） | 已刪除、圖已重拍 |
> | S18 | 08 §6 📝（選單沒有 `fw::TransformStamped`） | 已改寫、圖已重拍 |
> | S19 | 09 §8 ⚠️（兩個 false）、截圖 `service_bool_init.png` | 已刪除（連同那張圖） |
> | S20 | 09 §9 Persist 表格（default 與 ask 相同）、截圖 `params_persist_menu.png` | 已改寫、圖已重拍 |
> | S21 | 09 §2 ⚠️（切 kind 表單重來）、09 §10 ⚠️（desc 被帶過去） | §2 已改寫，§10 已刪除 |
> | S22 | 09 §11 ⚠️（rundb_validator.cpp） | 已刪除、圖已重拍 |
> | S23 | 09 §4 ⚠️（no type is given）、截圖 `type_crosses_boxes.png` | 已刪除、圖已重拍 |
> | S24 | 02 §5.2 ⚠️（`fw::TfBuffer` 要自己打、自己加 include 與函式庫） | 已刪除 |
> | S25、S26、S28、S31 | 沒有寫到；02–09 的 New Block 截圖是舊的版面 | 圖已重拍 |
> | S30 | 沒有寫到 | 10 §2（自動完成與說明各一張圖） |
> | S32 | 08 §6、§9、§10（選項只寫 YAML） | 已改寫、圖已重拍 |
> | S37 | 09 §11（`validate` 只能手改） | 已改寫、加圖（PR #64，已合併） |
> | S38 | 07 §13 | 已改寫、圖已重拍 |
> | S39 | 04 §3、§8.1，05 §7，06 §4（刪掉「清單沒有自己的前綴」的 📝）、§7.1，07 §16 | 已改寫、圖已重拍 |
> | S40 | 08 §9 | 圖已重拍 |
> | S41 | 04 §3、09 §9、§11（按 Auto layout 之前的圖） | 圖已重拍 |
> | S43、S44 | 09 §10 | 已改寫、圖已重拍 |
> | S46 | 04 §8.3（新的一節）、02 §13.1 | 已改寫、加圖 |
| S47 | 剛開視窗時，C++ 檔上方沒有「Edit in fw Block Editor」 | 視窗重新載入後直接開 `.cpp`，連結不出現；打開過一張圖或 **fw Library** 之後才有。擴充功能這時還沒有啟動：`package.json` 的 `activationEvents` 沒有 C++。詢問要不要加 clangd 的訊息也會晚到（2027-01-03 在 UI lab 查到） | 專案裡有 fw 的檔案時就啟動（例如 `workspaceContains:graphs/*.graph.yaml`），加一個「沒有開過圖也看得到連結」的測試。很小，可以和下一個編輯器的改動一起做。**還沒有做** | 沒有寫到 |

| # | 項目 | 現象 | 查到的原因與方向 |
|---|---|---|---|
| S6 | Handlers 沒有列時整塊消失 | algorithm 切到 class、加上 period 會多一列 handler；把 period 的值刪掉後，Handlers 整個區塊直接不見，不是顯示 `Handlers (0)`。操作可以讓它回來，但會嚇到人 | `webview/spec_editor.tsx` 只在 `rows.length > 0` 時畫 `HandlersTable`（否則只在有 signatures 時畫「Its function」）。改成永遠顯示區塊，沒有列時寫 `Handlers (0)` 與「加一個 trigger 輸入、period，或從 + Handler 加」 **完成（2027-01-01）**：區塊一直在；沒有列時寫加什麼會帶來 handler，已經有東西會帶來、只是檢查出錯時，寫「先修正 Problems 的錯誤」。 |
| S7 | function 切到 class 時誤報 `Handlers (1)` | 空的 algorithm 從 function 切到 class，表上有一列 `period MyAlgorithm`，但 class 一開始沒有 `operator()`；Problems 有對應的警告 | function 時 fw 回的列是「沒有東西啟動它」的佔位（`period` 而且沒有 period 值，`shared/spec_handlers.ts` 的 `isBrought` 把它算成有）；切換後沿用。切 form 時要以 class 的答案重算，或這種佔位列在 class 不顯示 **完成（2027-01-01）**：佔位列只在 function 顯示，空的 class 是 `Handlers (0)`。 |
| S8 | 單一 trigger 的 handler 名稱回不去 `operator()` | 只有一個 trigger 時 handler 是 `operator()`、不能命名（對）。加第二個 trigger 後可以改原本那列的名稱；刪掉第二個 trigger 後，只剩一個 trigger，名稱卻還是改過的，清空名稱也回不去 `operator()`，只能切 function 再切回 class | 改名把 handler 寫進 spec 自己的 `handlers`（`handlerRows` 對 spec 自己的列一律 `single: false`），之後沒有規則把它還原。要在不覆蓋舊檔使用者命名的前提下修：只剩一個 trigger 且名稱被清空（或仍是 fw 給的預設 `on_<port>`）時，拿掉 spec 的那一列，回到 fw 的 `operator()`；開舊檔時不自動改。補 unit 與 e2e 測試 **決定（2026-12-30）**：使用者自己取的名字保留，不自動改回；只在名稱被清空或仍是 fw 預設的 `on_<port>` 時回到 `operator()`，其他情況在那列旁提示「單一 trigger 可用 operator()：清空名稱」。 **完成（2027-01-01）**：照決定；sync 與 period 也一樣，只要啟動它的只剩一樣。名稱清空後，離開欄位時才換回。 |
| S9 | New Block 在視窗 reload 後消失 | 做到一半去吃飯，回來 VS Code reload 了，New Block 整個不見 | 草稿只在 webview 的記憶體。方向：webview `setState` + `registerWebviewPanelSerializer`，reload 後還原分頁與內容；另在擴充功能的 `workspaceState`（或容器內暫存檔）存最後一份草稿，Create 之後刪掉。不寫進專案。另外（2026-12-30 實測）：關掉 New Block 分頁時也不問就丟掉，沒存的分頁關閉前要問（VS Code 的 dirty 狀態） **決定（2026-12-30）**：做，且只有一個來源：草稿由擴充功能存在 `workspaceState`（webview 每次修改後延遲約 1 秒送出，依分頁 id 分開），`registerWebviewPanelSerializer` 只負責 reload 後重開分頁、從 `workspaceState` 取回內容，不另用 webview 的 `setState`（避免兩份互相覆蓋）。這樣 reload 與 VS Code 當掉都救得回來。Create 或確認丟棄後刪掉；超過 7 天的草稿自動清掉；取回時 spec 解析不了（例如升級 fw 後格式變了）就丟棄並告知。關分頁時有未建立內容要先問。 **完成（2027-01-01）**：照決定，差別有三：(1) webview 的 `setState` 只放分頁的 id，內容仍只有 `workspaceState` 一份；(2) VS Code 不讓擴充功能在 webview 分頁關閉「之前」問，所以關掉之後立即問，**Keep Editing** 以原來的內容重開；(3) 對 Edit block 未套用的修改也有效，7 天只算沒跟著視窗回來的分頁。只重新啟動擴充功能時 VS Code 留下的分頁不再有反應，關掉後會問是否重開（寫在 docs）。以真的 reload、強制關閉 VS Code、重啟容器驗過（`editor/test/restart`）。 |
| S10 | algorithm 的輸入看不出是 latest 還是參數 | driver 唯一的輸入就是參數，一看就知道；algorithm 的參數輸入與一般 latest 輸入在埠列表上長得一樣 | 埠列表與埠的面板：型別是參數（params）的 latest 輸入標成「params（config://）」，與一般 latest 分開顯示，說明它從參數檔來 **決定（2026-12-30）**：做，並一起標其他「不是從別的 block、而是從別處來」的輸入：`FW_PARAMS` 型別標 **params**（`config://`）；`FW_HARDWARE` 型別標 **hardware**（`robot://<robot>/hardware`，只能從這裡來）；`fw::TfBuffer` 標 **TF**（接內建 `tf_buffer` 的 `buffer`）；型別與專案中某個 fs_plugin 的型別相同的 latest 輸入，提示「可由 `<prefix>://` 供應」。圖編輯器的實例 Details 也用同一套標記。 **完成（2027-01-01）**：照決定（`shared/input_source.ts`）。查到 `fw::TfBuffer` 本身在編輯器裡還不好用，見 S24。 |
| S11 | `sync_exact` 勾了以後 slop 仍可改 | 勾 exact 後 `SYNC_SLOP` 還能輸入 | 照 UI 原則「顯示不能改的」：exact 時 slop 變灰並寫原因（或隱藏）；載入時若兩者並存要報錯或警告 **決定（2026-12-30）**：變灰（不隱藏），旁邊寫「exact 時不用 slop」。 **完成（2027-01-01）**：照決定；原因寫在 schema（`x-fw-why`），所有「現在不能用」的欄位與選項都用同一套。兩者並存時 fw 本來就拒絕。 |
| S12 | Resource 的 access 只有 read、write | 右側面板標題寫 `read, write, read_write`，下拉卻只有兩個 | 不是遺漏：`read_write` 只給 `fw/File`（`tools/fw/scaffold_block.cpp`：「read_write is for fw::File; a shared resource is read or write」），共用資源只有讀或寫。介面要說清楚：標題只列這個型別可用的值，或把 `read_write` 列出但變灰並寫「只有 fw/File」。另外（2026-12-30 實測）：resource 的型別選單裡沒有 `fw/File`，要在搜尋框打 `fw/File` 再按「Use “fw/File”」才選得到；選了之後 access 才變成 read、read_write。`fw/File` 要列在選單裡（並說明它是給第三方函式庫自己讀寫的檔案） **決定（2026-12-30）**：照上面兩點做（`fw/File` 列進選單；read_write 永遠列出，非 `fw/File` 時變灰並說明）。 **完成（2027-01-01）**：照決定；`fw/File` 時變灰的是 write。 |
| S13 | trigger 輸入的 queue 勾選框寫錯預設值 | 未勾時標籤寫「its own size and policy (else 16, drop_oldest)」，但執行時未宣告 `QUEUE` 的埠是深度 1（sync 10、上游 `STREAM(n)` 時 n；`src/resolve.cpp`、`descriptor.hpp:132`、docs `algorithm-function.md#queues`）。16 只是勾下去時填入的初值（`editor/webview/spec_widgets.tsx:1124,1135`） | 標籤改寫實際預設（「else 1, the newest; sync 10; STREAM(n) upstream」或依埠角色顯示），並與 docs 用同一句；加單元測試鎖住文字與 resolve 的預設一致。2026-12-30 寫教學時發現 **完成（2027-01-01）**：勾選框寫「its own size and policy」，下面一行依角色寫出沒有它時的深度（trigger 1、sync 10、上游 `STREAM(n)` 時 n）；預設值與圖編輯器同一個來源（`shared/queues.ts`），和 fw 用同一組 fixture 檢查。 |
| S14 | BT leaf 輸入角色的說明寫錯 | bt_action 的輸入角色選單只有 latest、inout，說明文字卻寫「trigger, latest, sync, inout」。algorithm 也一樣：選單沒有 inout，說明卻有 | 說明只列這個 kind 可用的角色（與選單同一個來源產生），加單元測試鎖住兩者一致。2026-12-30 寫教學時發現 **完成（2027-01-02）**：說明只列這個 kind 選得到的值，和選單同一個來源（fw 的 schema）；resource 的 access 也是。單元測試比對。 |
| S15 | 切到 bt_condition 時默默丟掉輸出與 inout | bt_action 有輸出、有 inout 輸入，切成 bt_condition 後輸出消失、inout 變 latest，沒有任何提示 | condition 不能有輸出、只有 latest 輸入是對的，但要說出來：切換前或切換後提示「bt_condition 沒有輸出：已移除 X；inout 改成 latest」，或可還原（切回 action 時帶回） **完成（2027-01-02）**：切換後，頁面最上面的 `Left out` 列出新的 kind 不能有的東西，例如 `outputs: out`、`role inout (now latest): in`；切回原來的 kind 就全部回來，中間改過的也保留。按 Create 寫成檔案之後才忘掉。 |
| S16 | 行為樹：leaf 的埠是自由文字、隱含 key 轉 tree input 很難 | (1) leaf Details 的埠是文字框，`{key}` 才是接 key，打錯就變常數；(2) 打 `{battery}` 生出隱含 key 後，「+ input battery」被拒，訊息是誤導的「there is a key 'battery' already: renaming to it would make the two one」；(3) 要從 Data 視圖把 key 的 role 改成 tree input，型別 quick pick 沒有預選（埠明明是 fw/float64）；(4) key 細節的 `type` 是自由文字框；(5) 錯誤消失後 tree 分頁仍顯示「!」 | (1) 埠欄位改成「key 選單 / 常數」兩種模式（選單列出現有 key 與「新 key…」）；(2) 已有同名隱含 key 時，「+ input」直接把它升格為 tree input（或訊息改成教使用者怎麼做）；(3) 型別預選埠的型別；(4) type 用型別選單；(5) 分頁標記跟著問題數更新。依 UI 原則：已知值用選單 **完成（2027-01-02）**：(1) 每個埠是一個選單：樹的 key 依角色分組，型別不合的變灰並說明原因；另有 `a constant`、`new key…`、`(not connected)`。(2) `+ input`、`+ output`、`+ blackboard` 先列出節點用到、樹還沒宣告的 key，選了就宣告它。(3) 已知的型別不再問；要問時，游標停在目前的型別。(4) key 的 type 是按鈕，打開 fw 的型別選單。(5) 查到「!」不是錯誤標記，是 VS Code 給 YAML 檔的圖示；圖與樹的分頁改用自己的圖示。 |
| S17 | 邊界 block 的 Details 顯示「No handlers known: is it in the manifest?」 | 圖上 ros_input（imu_in_1）的 Details 出現這句，像是出錯 | ros_input / ros_output / tf_output / ros_service_* 本來就沒有 handler：這幾個 kind 不顯示這句（或改寫成「no code: a ROS boundary block」） **完成（2027-01-02）**：改寫成「A ROS boundary: it has no handlers, fw receives and sends for it」。 |
| S18 | tf_output 型別選單沒有 `fw::TransformStamped` | 選單只有 `geometry_msgs/msg/TransformStamped`、`tf2_msgs/msg/TFMessage`，diffbot 範例卻用 `fw::TransformStamped` | 選單補上 `fw/TransformStamped`（確認 type ID）並加測試；或在 docs 說明兩者差別。查到（2026-12-30）：`fw::TransformStamped`（`fw/include/fw/ros/msgs/geometry.hpp`）的 wire 是 `geometry_msgs/msg/TransformStamped`，執行時的檢查（`src/validate.cpp:521`）看 wire，所以本來就接受；只有編輯器選單用 type ID 篩。改成選單以 wire 篩：列出 wire 是這兩種的所有型別（含 TypeAdapter 的），並加測試；其他「依 wire 限制」的選單一併檢查 **完成（2027-01-02）**：選單依 `.msg` 形式篩選，列出所有以這兩種訊息過 `/tf` 的型別，含專案自己的；`fw scaffold`、`fw spec` 原本只認這兩個 ID，也改成看 `.msg` 形式。 |
| S19 | service 的 bool 欄位 Init 選單有兩個 `false` | New Type → service → Response 的 `ok: bool`，Init 選單列「false, true, false」 | 預設值被當成一個選項又加了一次；去重，並檢查 type / params 的 bool Init 是否同樣 **完成（2027-01-02）**：沒有初值的 bool 就是 `false`，選單只有 true、false（type、service 都是）。params 的 Default 多一項 `from the file`：空白在那裡是另一個意思，檔案裡一定要有。 |
| S20 | params 的 Persist 選單「— default —」與「ask」是同一件事 | 選 ask 後產生的程式碼不變（`scaffold_struct.cpp:650` 只寫 `PERSIST(never)`） | 只留 ask（標成預設）與 never 兩項，或「— default — (ask)」一項；照 UI 原則，同一件事只有一個地方 **完成（2027-01-02）**：只有 `ask (default)` 與 `never`，選 ask 就是不寫。預設值由 fw 的 schema 給（`default`）。 |
| S21 | 切換 kind 時欄位殘留 | params → hardware 時欄位的 desc（"proportional gain"）帶過去；enum → msg 時 values 全丟、改給預設欄位，沒提示 | 規則一致：能對應的欄位（name、type、desc）帶過去，不能帶的在 Problems 或提示中說明；加 e2e 測試 **完成（2027-01-02）**：一條規則，寫在 `editor/shared/spec_kind_change.ts`：每個欄位留下新的 kind 能有的（以 fw 的 schema 為準），含 desc 與初值（params 的 default 就是 type 的 init）；不能有的列在 `Left out`，切回就回來（同 S15）。 |
| S22 | file_validator 的檔名不照 snake case | Name `RunDb` → `types/rundb_validator.cpp`、函式 `rundb_ok`；其他 kind 都是 `run_db` | 與其他 kind 用同一個 snake case 函式；舊檔不改名 **完成（2027-01-02）**：`types/run_db_validator.cpp` 與 `run_db_ok`。已有的檔案不改名，修改時函式名稱也照舊。 |
| S23 | type 選「Crosses boxes as a .msg」後的錯誤看不出要做什麼 | New Type → type → 選「Crosses boxes as a .msg, and is recorded as it」，還沒選 message 時 Problems 寫「no type is given: its ID is empty」，沒說是哪個欄位、要去哪裡選 | 訊息改成說明要做的事（例如「choose the message it crosses as」），Problems 的路徑指向單選鈕下方的 message 選單，點了能跳過去；該選單未選時直接標紅。教學 `09_new_types` §4 的 ⚠️ 屆時刪掉。2026-12-30 寫教學時發現 **完成（2027-01-02）**：訊息是「choose the .msg it crosses boxes as: its ID is empty」，其他要選型別的地方也都寫出要選的是什麼。Message 選單標紅，點 Problems 的那一則就跳到它；窄的頁面上也看得到它（S28）。 |
| S24 | 型別選單沒有 `fw::TfBuffer` | 要接 `tf_buffer` 的 block，型別選單找不到 `fw::TfBuffer`；用「C++ type…」自己打，寫出的檔案也建不起來 | `fw types` 不列它：它在 `fw/ros/tf.hpp`（`fw/fw.hpp` 不含），程式碼在 `fw::tf`。目前要手動加 `#include "fw/ros/tf.hpp"` 與 `fw_add_blocks(LIBRARIES fw::tf)`（2027-01-01 寫進 `concepts/boxes-ros.md` 與教學）。方向：`fw types` 列出它，scaffold 像 ROS 型別一樣自己加 include 與連結。2026-12-31 做 S10 時查到，**待定** **完成（2027-01-01）**：`fw types` 列出 `fw/TfBuffer`，scaffold、`fw scaffold --spec`、`fw spec apply` 都會加 `#include "fw/ros/tf.hpp"` 並連結 `fw::tf`。 |
| S25 | New Block 右側面板有水平捲軸 | 顯示 block 自己的屬性時，面板底部出現水平捲軸 | `max_wait` 那一列有一顆隱藏的 `{cpp}` 按鈕，仍佔寬度，讓面板多出約 20 px。拿掉它佔的位置。2026-12-31 在 UI lab 看到，**待定** **完成（2027-01-02）**：沒有按鈕時不再佔位置。 |
| S26 | New Block 開著時新增的型別不會出現 | 分頁開著時，手寫一個新的 `FW_REGISTER_TYPE` 標頭，型別選單沒有它，要關掉分頁再開 | 型別清單只在開分頁與「+ New type…」之後讀（`src/spec_editor.ts` 的 `refreshTypes`）。方向：打開型別選單時或 `types/`、`params/` 的檔案變動時重讀。2026-12-31 在 UI lab 看到，**待定** **完成（2027-01-02）**：打開型別選單時就重讀一次，不必關分頁。 |
| S27 | `fw spec apply` 會默默丟掉輸入 | 對已有的 class 套用 `handlers: []` 而輸入只剩一個的 spec，會刪掉所有 `ON(...)`，連同只在 `ON` 裡宣告的輸入；沒有任何提示 | 介面走不到這裡（編輯器不會送出這樣的 spec），只有自己寫 spec 的人（含 Claude Code）會遇到。方向：剩下的輸入改寫成 `INPUTS(...)` 與 `operator()`，或拒絕並說明。2026-12-30 做 S8 時查到，**待定** **決定（2027-01-01）**：拒絕，並寫出怎麼改 spec 才能套用（例如把剩下的輸入寫進 `inputs`，或明寫 handler），讓寫 spec 的人（含 agent）修正後照樣用 `fw spec apply`。 **完成（2027-01-01）**：拒絕，`/inputs/<i>` 的問題列出要放進 `handlers` 的內容：檔案裡還成立的每個 handler（急停、整組 sync、計時、生命週期都照原樣），補上後再套用一次。`fw spec check --edit` 也會說。 |
| S28 | New Block 開在圖旁邊時按鈕被切掉 | 從圖的「+ New block…」開出的分頁在右半邊（1440×900 的視窗約 690 px 寬），卡片只剩約 300 px：「Inputs (0)」折成兩行、`+ Input` 超出欄位，`+ Output` 右邊被切掉 | 卡片固定三欄，不隨寬度改排。方向：窄的時候輸入、輸出改成上下排（container query），或把右側面板移到下面。2027-01-01 在 UI lab 看到，原本就這樣，**待定** **完成（2027-01-02）**：和 S31 同一套規則，依頁面寬度排：不到 880 px 時，右側面板移到 block 下方；不到 500 px 時，輸入與輸出上下排，一列放不下的換行；到 VS Code 最窄的編輯器（220 px）都不切掉東西。型別頁在窄的時候把高度留給欄位。 |
| S29 | lockstep 下用外部工具錄檔會漏掉開頭 | 用 `ros2 bag record` 之類的外部節點錄 lockstep 的執行，約每 100 次啟動有一次少了框最先送出的幾則；兩次執行拿來比對時，會以為結果不同 | lockstep 只等世界與框，不等旁聽者（原因與量測在 `issues/2027-01-01-sim-observer-misses-first-messages.md`，隨分支 `test/sim-observer-first-messages` 進來）。[sim.md](../../fw/docs/concepts/sim.md) 的 lockstep 一節沒有寫。方向：加一段說明，並寫出完整記錄的做法：用 fw 自己的錄製（在框內寫檔），或等錄製端收到第一則之後讓世界 reset。2027-01-01 壓測時查到，放進編輯器的 PR **完成（2027-01-02）**：`concepts/sim.md` 的 lockstep 一節加了一段，做法是上面兩種。 |
| S30 | block 的程式碼打 `ctx.` 沒有自動完成 | 使用者不知道 `ctx` 底下有什麼；教學與文件只零散提到幾個 | 查到（2027-01-01）：新專案的 dev container 只裝 fw 的兩個擴充功能，沒有 C++ 語言伺服器；`CMakeLists.txt` 也沒有 `CMAKE_EXPORT_COMPILE_COMMANDS`，所以 VS Code 完全不認得 fw 的標頭。方向：範本加 clangd（或 C/C++ 擴充功能）與 compile_commands，`fw new` 與既有專案都要；`Context`、`DriverContext`、`PluginContext`、`ReadContext` 的每個函式補上一行說明（自動完成會顯示）。另見教學 T2。2027-01-01 使用者提出，**待定** **fw 這邊完成（2027-01-01）**：基底映像內建 clangd（多 121 MB）；`fw new` 的 dev container 裝 clangd 擴充功能；`find_package(fw)` 就會輸出 compile_commands（block、測試、專案自己的函式庫都在內），所以既有專案不必改 `CMakeLists.txt`，colcon 匯整到 `build/`，clangd 直接找得到；四種 context 的公開函式都有說明。實測 `ctx.` 會列出所有函式與參數；clangd 的清單不帶標頭檔裡的說明，滑鼠停在函式上才顯示。**還剩**：編輯器對既有專案的一次性提示（編輯器那個 PR）。 **編輯器這邊完成（2027-01-02）**：專案的 `devcontainer.json` 沒有 clangd，也沒裝其他 C++ 自動完成的擴充功能時，第一次打開 C++ 檔會問一次；按 **Add clangd** 就寫進去，並在這個視窗安裝。 |
| S31 | 大螢幕上 New Block 的卡片很小、邊緣大片空白 | 寬的視窗裡，左上方加輸入輸出的卡片維持原寸，右側與下方留很大空白；沒有其他內容的 block（例如 mcap driver）最明顯 | 卡片寬度固定。方向：卡片隨可用寬度伸展（有上限），內容少時置中或縮小留白；與 S28（太窄）一起用同一套版面規則處理。2027-01-01 使用者提出，**待定** **完成（2027-01-02）**：1600 px 以上時，下方的 Problems、Preview 移到 block 旁邊，和它等高；block 隨寬度伸展，最寬 1200 px。 |
| S32 | ROS 邊界 block 的選項只能手改圖檔 | topic 的 `qos`、ros_input / ros_output 的 `stamp`、tf_output 的 `static`、服務的 `name` 與 `timeout`，Details 只能改 topic 名稱 | 照 UI 原則「選項固定的用選單」：在 Details 每個埠下加這些欄位（qos 用 #53 跨框連線的同一組元件，stamp 與 static 用選單，timeout 用時間欄位），寫入時保留註解（加進 `unit_comments.ts` 的 CASES）。教學 08 §10 屆時改成截圖。2027-01-01 使用者提出，**待定** **完成（2027-01-02）**：Details 的每個 topic 下面是它的選項：`stamp`、`reliability`、`depth`、`durability`，tf_output 是 `/tf` 或 `/tf_static`；service 是 `timeout` 與 `max_inflight`。選單標出預設值，選它就不寫進檔案；註解保留。服務的名稱與 timeout 原本就能用 `Change…` 改。哪些 stamp 能用和 fw 用同一組 fixture 檢查（`tests/fixtures/rules/stamps.yaml`）。 |
| S33 | 寫入檔案的 plugin 沒有安全寫入 | 寫入埠的 handler 直接對 `ctx.path()` 用 fstream 寫；寫到一半當掉，檔案就是壞的，也沒有備份。`fw::File` 資源有 `backup_on_open`、`after_crash`，`out://` 用 `write_file`（寫完並 fsync），plugin 卻都沒有 | 要決定 fw 幫到哪裡：(a) 只在文件說清楚，由 plugin 自己寫暫存檔再 rename；(b) `PluginContext` 提供安全寫入（先寫暫存檔，eos 時 fsync 再 rename），或套用 `fw::File` 的備份選項。(b) 可能改 ABI（`PluginContext` 加虛擬函式），只能進 minor。另見教學 T5。2027-01-01 使用者提出，**待定** **決定（2027-01-01）**：這次做 (a)，文件寫清楚 plugin 自己要怎麼寫才不會寫壞檔案；(b) 記在 [多組 sync 與例外次數查詢](2026-12-30-plan-sync-groups-and-exception-count.md) 那份要改 ABI 的計畫。 **(a) 完成（2027-01-01）**：`concepts/files.md`「寫入時不弄壞檔案」，範例實際跑過（正常結束、沒有資料進來、`kill -9`、Ctrl-C）。 |
| S34 | block 沒辦法寫單元測試 | 只有 function 形式的 algorithm 能直接呼叫；class、driver、plugin、device 的函式都要傳入 `ctx`，fw 沒有測試用的替身，只能寫整張圖的組合測試 | **決定（2027-01-01）**：做。`fw/testing.hpp` 提供四種 context（`Context`、`DriverContext`、`PluginContext`、`ReadContext`）的替身：依 block 的註冊建好，記下送出、回報、呼叫了什麼，參數由測試給，`sleep_for`、`sleep_period` 不睡而讓時間往前跳。只實作公開的介面，執行環境不加任何入口，不改既有類別（不影響 ABI），進 0.4.0。限縮在測試，四層：(1) 獨立的 `fw::testing`，`fw/fw.hpp` 不含；(2) 只有新的 `fw_add_test()` 能連結它，`fw_add_blocks()` 的函式庫連到它就建置失敗並說明；(3) 沒有 `FW_TESTING` 時標頭直接編譯錯誤，只有 `fw_add_test()` 定義它；(4) 它的函式庫帶標記，`fw_container` 載入 block 函式庫時見到就拒絕。文件寫明 device 的測試要讓程式透過介面碰硬體，測試時換成假的。教學每章的 block 都附這種單元測試（T0） **完成（2027-01-01）**：`fw/testing.hpp`、`fw_add_test()`（包 `ament_add_gtest`，`colcon test` 執行）、`guides/testing.md`；另有 `FakeReply`、`FakeRequest`。四層限縮各有測試（`fw_add_test`、`loader`）；基底映像的驗收照指南寫一個測試並執行。 |
| S35 | 把輸出標成 device 時，`SAFE_STOP` 沒有送它 | 在已有的 class 上勾選輸出的 **device**，寫出的是 `SAFE_STOP(&X::safe_stop)`，少了 `EMITS("out")`，函式也沒有這個參數；之後再勾另一個輸出也不會更新。`fw check` 會擋下這樣的圖，但只能自己改程式 | **完成（2027-01-01）**：做 S27 時查到，一起修。`SAFE_STOP` 的 `EMITS` 與函式的參數跟著 spec 的 `device: true`，檔案原本的順序與參數寫法留著；只改 device 或 watchdog 時，也不再重寫沒變的埠。 |
| S36 | 沒有 `handlers` 的 spec 會換掉檔案裡的 handler | 對已有的 class 或 device 套用沒有 `handlers`（或 `[]`）的 spec，fw 改用自己命名的空 handler：`ON_EMERGENCY` 變成一般的 `ON`，`SAFE_STOP` 變成什麼都不送的空函式，device 的寫入函式也變成空的。原本的函式留在檔案裡，但不再被呼叫；只有 `todo` 的「removed handler ... from registration」提到 | 只有自己寫 spec 的人（含 Claude Code）會遇到，編輯器一定送出完整的 `handlers`。方向：(a) 和 S27 一樣拒絕，並列出檔案的 handler；(b) 沒寫就保留檔案的。2027-01-01 做 S27 時查到。**決定（2027-01-01）**：(a)，放進編輯器的 PR；清單已經由 S27 做好，改動很小。 **完成（2027-01-02）**：照決定。完全沒寫 `handlers`，或漏掉觸發輸入、device 讀取、`SAFE_STOP` 的 handler，而檔案裡有自己的，就拒絕，並列出要放進 `handlers` 的內容。寫 `"handlers": []` 仍可以拿掉自己加的 handler。 |
| S37 | 圖檔還有只能改文字的設定 | 2027-01-02 盤點後列在 [limits.md](../../fw/docs/reference/limits.md)：框的 `priority`、`on_crash`、`stop_timeout` 等；block 的 `threads`、`max_wait`、`input_timeout`、`watchdog`、`actuate`、`period`、`max_restarts`、`restart_window`，內建 block 的 `op`、`init`；資源的 `copy_on_open`、`validate`；連線的 `link`；寫入資源的 `queue`；圖的 `mode`、`cores`；tap 的 `checkpoint` | 照 UI 原則放進 Details：值固定的用選單（`validate` 列出專案註冊的 file_validator，`on_crash` 列出各種處置），寫入時保留註解，和預設值相同的不寫。教學 09 §11 要用到 `validate`（T8），至少先做它與 `copy_on_open`。**決定（2027-01-02）**：這兩項隨教學先做，其餘移到 [手把之前的框架工作](2026-12-30-plan-sync-groups-and-exception-count.md) §4 |

### 做教學時查到的（2026-12-31 到 2027-01-02，照著教學每一步在 UI lab 做一遍）

> **決定（2027-01-02）**：S38–S46 都做，S38–S42、S44–S46 照「方向」欄，S43 擴大為下面那一小節。一個分支、一個 PR，對 main 開。教學照現在的畫面寫；做了哪一列，就改教學對應的地方。

| # | 項目 | 現象 | 方向 | 教學位置 |
|---|---|---|---|---|
| S38 | 樹的 enum 埠選「a constant」要自己打值 | leaf 的 `side` 是 `demo/Side`（ABOVE、BELOW），選 `a constant` 後是文字框，打錯要等檢查才知道 | 已知的值用選單：enum 列出它的值，bool 列 true、false。**完成（2027-01-02，PR #66）**：照方向欄，key 的 `init` 也是 | 07 §13 |
| S39 | **Connect a URI…** 的清單不看埠的型別 | 任何輸入都列出 `config/` 的檔案，接不起來的也列；專案自己的前綴（`csv://`）反而沒有，要選 `New URI…` 自己打 | 依型別列：參數埠列 `config://`；型別和某個 fs_plugin 的輸出或寫入埠相同時，列它的前綴與那個資料夾裡的檔案；hardware 埠列 `robot://`。**完成（2027-01-02，PR #66）**：照方向欄；新檔案從 `New csv://…` 這樣的一列開始，只要打檔名；沒有 URI 接得起來時寫出原因 | 04 §3、06 §4 |
| S40 | **Create & Build** 之後也問「Dropped outside the boxes: the box for it」 | 沒有拖拉，是從圖的 `+ New block…` 建立的，句子說不通 | 這個入口的問題改成「The box for it」。**完成（2027-01-02，PR #66）**：不分入口都是「The box to put <名稱> in」 | 08 §9 |
| S41 | 剛放進圖的 block 會蓋到 robot 卡 | 放了 block、框變大之後，和 robot 卡重疊，按 Auto layout 才分開 | 框變大時把 robot 卡往旁邊推，或 robot 卡固定在框的左邊界之外。**完成（2027-01-02，PR #66）**：在畫布上放或拖之後，被框蓋到的 robot 卡移到最近的空位；只是打開圖不會動它 | 各章的圖都先按了 Auto layout |
| S42 | Preview 分頁寫「Fix errors above」 | 錯誤在旁邊的 Problems 分頁（寬的視窗才在上面） | 改成「Fix the errors in Problems」。**完成（2027-01-02，PR #66）**：照方向欄 | 沒有寫到 |
| S43 | **Add robot…** 沒有列出專案自己的機器人；兩份同名的機器人內容不同也照樣連得上模擬 | 專案有 `robots/test_motor/robot.yaml`，清單只有 `/robots` 的與 `A robot.yaml…`，要用檔案對話框去找。內容不同的那一半見下面 | 清單加上專案 `robots/*/robot.yaml` 並標明和共用的是否相同；連線時比對；一鍵同步。見「S43 的設計」。**完成（2027-01-02，PR #66）**：照設計 | 09 §10 |
| S44 | hardware 的 **Import all** 留下範例欄位 | 從 robot.yaml 匯入後，新頁面附的範例 `wheel_radius` 還在，要自己刪 | 範例欄位沒有動過時，匯入就取代它。**完成（2027-01-02，PR #66）**：照方向欄，一次選一個也是 | 09 §10 |
| S45 | 檔案資源的訊息裡路徑有兩個斜線 | `…/demo//data/log.csv`；只是不好看 | 組路徑時去掉多的斜線。**完成（2027-01-02，PR #66）**：函式庫與指令共用同一個函式 | 沒有寫到 |
| S46 | 圖的 `mode: job` 只能改文字 | 圖的 Details 只有 `use_sim_time` | 已在 S37 移出的部分（[手把之前的框架工作](2026-12-30-plan-sync-groups-and-exception-count.md) §4），列在這裡是因為每一章的 demo 都用到它，建議先做。**完成（2027-01-02，PR #66）**：圖的 Details 有 `mode` 選單，指令是 `fw graph edit` 的 `set_graph` | 02 §13、04 §8 |

#### S43 的設計：同一台機器人要真的同一台

**現況（2027-01-02 實測）**：圖用的 `rover` 與世界的 `rover` 名字相同，imu 的頻率與 frame、關節名、相機解析度、`wheel_radius` 都不同，`fw check` 通過，也連得上，沒有任何警告。連線時只看 `name`、協定與 ROS 版本、圖有接的資源在不在與種類；`hardware:` 只在圖接了 `robot://…/hardware` 時才比。fw_sim 的「Import from a folder…」遇到同名的會拒絕，要先刪掉再匯入，所以專案的機器人改了之後沒有更新共用那份的方法。

**不禁止專案自己的機器人連模擬**：`diffbot_fw` 的圖就是指向專案自己的機器人，同一張圖跑實機也跑模擬。

**比對的規則（決定，2027-01-02）**：只有一條，不看是哪個欄位。兩份 `robot.yaml` 解析成資料後必須相同：

- 註解、排版、同一層的鍵的先後、`200` 與 `200.0` 不算不同；層級、清單的順序、多的、少的、值不同的都算，fw 不認識的鍵也算。
- `model:` 指到的檔案內容也要相同。它再指到的 mesh 不比；同步時一起複製。
- 不同就不啟動，列出每一處的路徑與兩邊的值，並寫出怎麼同步。取代現在只在接了 `hardware` 時才做的比對。
- 真的是另一台機器人，就取另一個 `name`。

**和誰比**：世界實際載入的內容。fw_sim 下一版在 `/fw_sim/world` 的 instance 加上它載入的描述與 `model` 檔的雜湊（`proto_minor` 3，舊的讀者不受影響）；較舊的 fw_sim 沒有送，就比 `robot_dir` 裡的檔案。少了這一步，同步之後忘了按 Reload，檔案相同而世界還是舊的，會比不出來。

**同步**：兩個方向都要，介面與指令都要。

| 做什麼 | 指令（暫定） | 介面 |
|---|---|---|
| 看是否相同、差在哪 | `fw robots diff [<name>] [--json]`；不同時結束碼是 1 | 圖上的 robot 卡標示：和共用的相同、有幾處不同、共用資料夾裡沒有。點開在 Details 列出每一處 |
| 專案 → 共用 | `fw robots sync <name> --to-shared` | 同一處的按鈕 **Update the shared robot** |
| 共用 → 專案 | `fw robots sync <name> --from-shared` | 同一處的按鈕 **Take the shared robot** |
| 列出可用的 | `fw robots list`，加上專案自己的與其狀態 | **Add robot…** 的清單，標示同上 |

- 執行前列出會改的檔案，介面先讓人確認（`--dry-run` 只列）。複製整個機器人資料夾，不碰 `.git`，目標多出來的檔案不刪，只列出來。
- 會被蓋掉的檔案有還沒 commit 的修改時不做，說明是哪幾個；指令加 `--force`，介面另外確認一次。
- 連線時因為不同而停下來，Problems 的訊息直接帶到那張卡。有 sim target 的圖，`fw check` 也先警告，不必等到啟動。
- 共用那份是一個 git repository：同步後是它的未提交修改，commit 與 push 仍在 fw_sim 做。

**誰寫共用資料夾（決定，2027-01-02）：fw，掛載改成可寫**。它在 fw 的開發容器裡原本是唯讀掛載（`/robots`），「專案 → 共用」寫不進去。`fw new` 改寫可寫的掛載；既有專案用 `fw robots migrate`（或畫布上的更新按鈕）加 Rebuild Container，還沒更新的專案按同步時說明要這樣做。fw 只在 `sync` 時寫那一台的資料夾；模擬世界那邊的掛載仍是唯讀。不採用由 fw_sim 來寫：要換視窗，也要讓它知道專案在哪。

**測試**：規則的每一種情況（上面列的相同與不同）；兩個方向的同步、未提交的修改、唯讀的掛載；連線時不同就停、同步後就連得上（`fw_sim_mock`）；畫布上的標示與按鈕。

## 2. 文件重整與補強（依頁面記錄）

> **狀態（2027-01-03）**：下面列出的五頁（`basics`、`project`、`algorithm-function`、`algorithm-class`、`device`）中英都改寫好了，八張舊圖也重拍了，在分支 `docs/concepts-restructure`（還沒有 push：要等多組 sync 的 PR 合併後才對 main 開）。`concepts/` 其餘 13 頁還提到 `ekf_nav`，使用者還沒讀到那裡，沒有動。

**共通原則（所有 `concepts/` 頁面比照辦理）**：
- **一步一步的介面教學（2026-12-30 使用者回饋：圖太少、不夠仔細，沒有全面想過使用者不懂什麼）**：以 `~/Desktop/code/tutorial` 的寫法為範本（每一步一張截圖，先講介面每一塊是做什麼的，再講概念），每一種 New Block 都要有一章，和 `concepts/` 的概念頁互相連結：概念頁講為什麼，教學講在介面的哪裡做。教學定稿後搬進 `fw/docs/`（中英兩份），截圖的產生方式要能重跑（ui-lab），介面改了能重拍。
- **去除 AI 味與高密度規則堆疊**：降低抽象密度，先講清楚用途與最小例子，再講規則，結構朝 ROS 2 Docs 靠攏。
- **概念篇不依賴過時範例專案（如 `ekf_nav`）**：`concepts/` 盡可能不引用外部範例專案的特定程式碼，需要示範時直接附一段自給自足的最小範例或 pseudo code。
- **盡可能附上介面截圖，順便反查 UI 缺口**：提到建立 block、設定埠／佇列／選項或操作圖檔時，盡量附上對應的 `fw editor` / Block 編輯器截圖，藉此強迫檢查是否仍有「只能改文字、無法用介面設定」的功能缺口，查到就補進上表小修計畫。
- **現有的圖一起重拍**：`fw/docs/img/` 的 8 張是 v0.2.1 時拍的。文字引用的部分都還對得上，但 S2、S4 之後畫面多了東西：`b3-startup-taps.png` 的詳情少了 **Inputs**，`b3-new-group.png` 少了寫著 `Graph` 的 **Details** 列。

### `fw/docs/concepts/basics.md`

1. **接線圖**：在「程式碼只宣告埠、接線寫在圖檔裡」的 YAML 後補一張接線圖，讓讀者直接從圖理解實例、埠與邊。
2. **ROS 邊界 vs `tap` / 一般 publish**：補一段清楚對比：
   - **ROS 邊界**：圖對外的正式 ROS topic / service / TF 介面（與圖外 ROS 節點互動）。
   - **跨框自動轉 ROS topic**：框架內部通訊細節，使用者不直接操作。
   - **`tap`**：除錯、觀測與錄製用的旁聽通道，不改圖拓撲、也不應拿來當正式對外介面。
3. **行程框（box）示意圖**：在「行程框」段落補一張圖，畫出多框架構、框內零複製指標傳遞、跨框經 ROS 2 topic 序列化，以及各自獨立的 worker 執行緒池。
4. **`Msg<T>` 與 race condition 警告**：說明 `Msg<T>` 底層是 `shared_ptr<const T>`，對純值型別多執行緒同時讀取沒有 data race；但明確警告兩種踩雷情況：
   - `T` 內部含裸指標或 `shared_ptr<U>` 指向可變物件（shallow const）或 `mutable` 成員時，寫入會造成 data race。
   - 禁止對 `Msg<T>` 做 `const_cast` 修改內容。
   - （順帶提醒：長期持有 `Msg<T>` 會延後大型資料的記憶體釋放。）
5. **`fw::parallel_for` 加鎖規則與限制**：明確說明：
   - 各 iteration 若只讀唯讀輸入、各自寫入不重疊的索引（如預先 `resize` 好的 `out[i]`），**不需加鎖**。
   - 若多個 iteration 會同時寫入同一個共享變數或容器（如 `push_back`、累加器、class 成員），**必須自行加鎖**（或使用 `std::atomic` / thread-local 歸約）；框架的 block 互斥保護不包含 `parallel_for` 內部執行緒。
   - 警告：迴圈本體內不可呼叫 `ctx.report`、`ctx.call` 或 `reply`。
6. **錯誤處理程式範例**：補上兩種寫法的對照範例：
   - 直接 `throw` → 框架捕捉並轉 `degraded`，不中止行程。
   - 自行 `try { ... } catch (...) { ctx.report(fw::Health::error, "..."); }` → 明確回報 `error` 以觸發 `on_error` 處置。
   - （例外次數查詢已移到 [另一份計畫](2026-12-30-plan-sync-groups-and-exception-count.md) §2；在它實作前，註明可自行在 `try/catch` 維護計數，實作後補上用法。）
7. **生命週期圖解與差異說明**（同步檢視 `algorithm-class.md` 的生命週期表格）：補上 `Unconfigured ↔ Inactive ↔ Active` 狀態流轉，並直接對照兩種情境：
   - **一般單次執行**（實機啟動到 Ctrl-C、或跑一次 mcap job）：確實只是線性跑一次 `configure → activate → running → (eos) → deactivate → cleanup`。
   - **會反覆 `deactivate ↔ activate`（不重建實例、不重跑 `ON_CONFIGURE`）的三種情境**：
     1. 每個行程框本質上是 ROS 2 `LifecycleNode`，外部可直接用 `ros2 lifecycle set <node> deactivate` / `activate` 暫停與恢復；
     2. 模擬器（`fw_sim`）重置世界（reset）時，框走 `deactivate → 世界重置 → activate` 開始新 epoch；
     3. `on_error: stop_box` 讓框停在 `Inactive` 後，外部排除問題再重新 `activate`。
   - 因此才拆成兩對：`ON_CONFIGURE` / `ON_CLEANUP` 放「只做一次的重資源初始化與釋放」（載入模型、開檔、配記憶體），`ON_ACTIVATE` / `ON_DEACTIVATE` 放「每次開跑歸零、暫停時收住的動態狀態」（濾波器時間、PID 積分項、狀態機旗標、暫停裝置輸出）。

### `fw/docs/concepts/project.md`

1. **目錄樹格式統一與排版修正**：
   - `drivers/`、`algorithms/`、`devices/` 在 `fw_add_blocks()` 裡的掃描規則完全相同（皆遞迴收集 `.cpp`，子資料夾自由安排），移除 `drivers/<name>/` 不一致的寫法並補齊說明。
   - 避免把超長說明直接塞在目錄樹程式碼區塊右側造成換行破版；改成「乾淨的目錄樹 + 下方分表說明各資料夾用途」。
2. **補齊 VS Code 操作截圖**：在提到畫布工具列按鈕（**Build**、**Run · real**、**Stop**）、點選 block 查看詳情面板、滑鼠懸停連線顯示速率的地方補上截圖。
3. **釐清 `fw viewer` 與詳情面板敘述**：
   - 說明「為何 `int` 不會出現在 `fw viewer`」：`fw viewer`／`tap` 只支援有 `.msg` 定義或宣告 `VIEW` 的型別，基本型別（如 `int`）不能 tap，所以這裡看不到；且避免在還沒介紹 `tap`/`stream` 的地方用過度壓縮的句子帶過（或移至錄製／觀測段落再講）。
   - 改寫 `` `in n` `2.0 /s · 14` `` 這種沒上下文的縮寫，先說明輸入埠名稱（`n`）並搭配截圖解釋「方向＋埠名、每秒速率、累計筆數」。
4. **修正「這四個步驟」的指涉斷裂**：前面 bash 區塊與「開發即反覆進行這四個步驟」隔了三段無關內容，且 `source install/setup.bash` 不必每次重跑；改為明確列出日常開發循環的步驟，不要跨段用「這四個步驟」回指。
5. **重組章節結構（用小標題切開無關主題）**：目前 `## 建置與執行` 把太多無關項目混成一團，重整時拆分為清楚的小節（例如：目錄結構、`fw_add_blocks` 與 `libs/`、`graphs/` vs `systems/`、首次建置與執行、日常開發循環、圖檔檢查 `fw check`、框架升級與常見建置訊息）。

### `fw/docs/concepts/algorithm-function.md`

1. **補上 New Block / Block 編輯器介面截圖**：
   - 開頭「註冊」補上 `New Block → Algorithm → Function` 的介面截圖。
   - 後續各主要章節（`latest` 埠、佇列、`PERIOD`、`sync`、`OPTIONS` 等）也都補上對應的 Block 編輯器／圖編輯器設定截圖，讓讀者知道在介面的哪裡改（並順手盤點是否有介面改不到的選項）。
2. **重組「參數的順序與形式」**：目前內容太散、沒重點，拆成清楚的子節或條列（固定參數順序、編譯錯誤怎麼看、輸入形式、輸出形式、時間戳記與送出時機），不要混成一坨。
3. **移除所有 `ekf_nav` 舊範例，改為自給自足的最小範例 / pseudo code**：
   - 開頭的 `scan_deskew`
   - 參數章節的 `scan_match`（「在地圖仍為空時不送出修正量」及後續相關敘述）
   - 定時執行的 `map_export`
   - `sync` 的範例（同步檢查是否需簡化）
   - `Context 與平行運算` 的 `optimize`（位姿圖最佳化）
4. **佇列章節補上介面說明**：
   - 說明在 **Block 編輯器（New Block）** 裡可以直接於 UI 設定預設 `queue`（depth 與 `drop_oldest` / `drop_newest`）並附圖。
   - 圖上針對單一實例覆寫 `queue:`：在圖編輯器選取 block，於 Details 的 **Inputs** 修改（`S4`，2027-01-01 完成；文字已寫進這一頁，截圖在重整時補上）。
5. **其他選項補上介面截圖**：標明 `SYNC_EXACT`、`SYNC_SLOP`、`MAX_WAIT`、`THREADS`、`FW_REENTRANT`、`RESTART_PROCESS` 各自在介面哪裡設定（實測若發現有無法在介面改的選項，補列入小修計畫）。

### `fw/docs/concepts/algorithm-class.md`

1. **移除所有 `ekf_nav` 舊範例**：包括「多個處理函式」的 `Ekf`、「單一處理函式」的 `Keyframer`、「ON_PERIOD」與「生命週期回呼」中引用 `Ekf` / `ekf_nav` 的段落，全部改為自給自足的最小範例或 pseudo code。
2. **「處理函式的參數順序」補上介面截圖**：放上 Block 編輯器裡各種 handler（`ON`、`ON_SYNC`、`ON_PERIOD`、`ON_CONFIGURE` 等）的建立與修改截圖，展示介面實際生成的函式簽名長什麼樣子、要怎麼改。
3. **調整章節順序**：目前「多個處理函式」與「ON_PERIOD」、「ON_SYNC 與 SYNC_TIMEOUT」之間夾了「處理函式的參數順序」等小節，結構斷裂；把各類處理函式（`ON`、`ON_PERIOD`、`ON_SYNC`）集中說明，參數順序與進階偵測放到相鄰且連貫的位置。
4. **「等待時間的偵測（`MAX_WAIT`）」補清楚說明與介面邊界**：
   - Block 編輯器（Spec Editor）可設定 `MAX_WAIT`（含 `fw::unbounded`）；
   - 圖檔上的單一實例覆寫（`max_wait: { port: 50ms }`）目前僅支援手改 `.graph.yaml`（不列入 UI 小修），在文件中註明並把觸發門檻、診斷解讀與設定方式說明仔細。
5. **「生命週期回呼與資料結束」補上 `activate` / `deactivate` 觸發機制**：不預設讀者熟悉 ROS 2 Lifecycle Node，明講一般單次執行與會反覆 `deactivate ↔ activate` 的三種情境（`ros2 lifecycle set`、`fw_sim` reset、`on_error: stop_box`），與 `basics.md` 互相呼應。

### `fw/docs/concepts/device.md`

1. **說明為什麼 device 沒有 `CALLS` / `SERVES`，並給替代方案**（2026-12-30 使用者讀 device 頁時問到；只補文件，不改設計、不另做評估）：
   - 原因：device 只代表那條實體連線，邏輯在致動者（換成模擬的 device 時邏輯照跑）；它的讀、寫、生命週期互斥，寫入在送出端執行緒當場執行、讀取每週期一次，隨時進來的 serve 請求會佔住它、讓控制迴圈的寫入等待；control-loop group 的成員本來就不可有 `CALLS` / `SERVES`；重播（圖上有 mcap driver）與 `mode: job` 時 device 不被呼叫，serve 永遠不會回應；device 沒有 `SAFE_STOP`，直接動硬體的 serve 會繞過致動者的停機與 watchdog。
   - 替代方案（在致動者做）：一次性命令（歸零、校正）由致動者 `SERVES`，收到請求後從輸出送命令到 device 的另一個寫通道（`ON(("home", ...))`）；查詢硬體狀態（韌體版本、溫度）由 device 在讀取時當輸出送出，需要時由 algorithm 以 latest 接住並 `SERVES` 回答；要「做完才回」時，致動者等 device 下一次讀到的結果再回覆。各附最小範例。
   - 中英兩份；`algorithm-class.md` 的致動者段落連過來。

## 3. 教學（`~/Desktop/code/tutorial`，之後移進 `fw/docs/`）

> 2027-01-01 使用者讀完文件與教學後提出。兩條大原則，適用每一章：
>
> - **A. 能用圖配文就用。** 描述介面的段落尤其如此：在編輯器裡做的步驟給截圖，YAML 只當「它寫了什麼」附在後面。介面做不到、只能手改檔案的，是介面的缺口（列進第 1 節）。
> - **B. 除了一步一步按按鈕，每章最後有一個真的能跑、看得到效果的 block**，各章的 block 鬆散地串成一張圖；不必每章都放圖，自然就好。動手前先提出每章的 demo 給使用者同意（草案見下表的 T0）。

| # | 章 | 項目 | 說明 |
|---|---|---|---|
| T0 | 全部 | 每章一個專門教學用的 block，附測試 | **決定（2027-01-01）**：不串成故事，每章一個獨立的小 block，後面的章可以重用前面的。放在 `fw/examples/` 的新範例專案，ctest 與 CI 都跑，教學貼的程式碼與能跑的一致。單元測試用 S34 的替身，組合測試用 `mode: job` 的小圖（讀檔、寫 `out://`、與預期檔比對）；device 在 job 模式不被呼叫，用一般的圖跑幾秒。02 `moving_average`（最近 N 筆的平均，N 從參數）；03 `sim_motor`（程式裡的一階馬達：寫目標速度、每 10 ms 讀回）；04 `sine_source`（正弦波，送滿 N 筆就 eos）；05 `sine_replay`（重播 04 的錄檔，筆數與數值相同）；06 `csv://`（讀寫 CSV，與 02 組成 CSV → 平均 → CSV）；07 `threshold` 樹（condition `above`、action `count`，比對每次的 status）；08 `avg_in`、`avg_out` 與 `reset` 服務（Python 送、收、呼叫）；09 `AverageParams`、`MotorSpec`（hardware）、`Mode`（enum）、`Sample.msg`、`Reset` 服務、CSV 的 file_validator，由用到它們的 block 一起測 **完成（2027-01-02，PR 待合併）**：`fw/examples/demo/`，九張圖；有程式碼的 block 都有單元測試，`SineReplay`、`CsvLog` 與 ROS 的三個由圖的測試比對輸出；`demo_project` 測試建置它並跑每一張圖。和草案不同的：數值是 `std_msgs/msg/Float64`；樹的 condition 是 `beyond`，enum 是 `Side`；ROS block 叫 `value_in`、`mean_out`、`reset_in`；多了幾個小幫手（`PlaySeries`、`ResetBridge`、`stamp_sample`、`CsvLog`、`SpeedCommand`）與第 10 章的 `check_range`；「CSV → 平均 → CSV」跑到按停止為止。教學的程式碼由 `tools/demo_code.py` 從這個專案填入，`--check` 檢查有沒有過期。 |
| T1 | 04 §3 | driver 的參數怎麼接 config 檔：只有 YAML | 改成在圖上操作的截圖：把 block 放進圖、從 palette 或右鍵接 `config://`、選檔案；YAML 附在後面 **完成（2027-01-02）** |
| T2 | 新的一章 | `ctx` 能做什麼 | 四種 context（algorithm 的 `Context`、driver、plugin、device 的讀取）各有什麼函式、什麼時候能用（例如 `parallel_for` 裡不能用 `ctx`）；與 S30 的自動完成一起做 **完成（2027-01-02）**：第 10 章 `10_context`，含自動完成的圖、`report`、`parallel_for`、不能用 `ctx` 的地方，範例是 `check_range`。 |
| T3 | 05 §5 | mcap driver 放進圖：只有文字與 YAML | 兩個詢問（選錄檔、選 topic）與 **Change…** 都截圖；錄檔的 topic 怎麼對到輸出埠寫清楚：埠依型別列出可播的 topic、三種來源的 channel 名稱怎麼讀、同型別多個 topic 時怎麼選、之後怎麼改 **完成（2027-01-02）** |
| T4 | 05 §6、09 §9、§10 | 參數與 hardware 怎麼接：只有 YAML | 同 T1：`config://`、`robot://<robot>/hardware` 在圖上怎麼接，截圖 **完成（2027-01-02）** |
| T5 | 06 §1、§6 | 為什麼要寫 plugin，而不是在 block 裡自己用 fstream | 說清楚 fw 幫了什麼：檔案放在哪（前綴就是專案資料夾，路徑由 fw 解析、打包時一起帶走）、誰可以讀（多個 block 共用一份）、變動時重讀、寫入有佇列與 degraded、錄製與重播看得到；以及目前沒有做的（寫到一半當掉的保護，S33）。內容依 S33 的決定 **完成（2027-01-02）** |
| T6 | 07 §15 | tree 放進圖：只有 YAML | 截圖：從 palette 拖進 tree、把上游的輸出接到它的 `battery`、看它的 `status` **完成（2027-01-02）** |
| T7 | 08 §10 | ROS 邊界的選項：只有 YAML | S32 已做好（2027-01-02）、文字已改寫，還差截圖 **完成（2027-01-02）** |
| T8 | 09 §11 | file_validator 怎麼用：只有 YAML | 截圖：在圖上的 `fw::File` 資源 Details 選 `validate`。介面還沒有它：S37 **完成（2027-01-02）**：S37 的 `validate` 與 `copy_on_open` 做好了（PR #64，已合併）。 |
