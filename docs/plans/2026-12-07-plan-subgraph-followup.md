# 子圖後續：檔案的來源、接腳的編輯、檢查的 target

> 狀態：2026-12-07 草案，待決事項見 §5。承接 [UX 與打包計畫](2026-12-03-plan-ux-and-packaging.md) 的子圖（§2）。本計畫處理使用 `orb_slam3_fw` 與 `diffbot_fw` 時發現的三件事：
>
> 1. 已安裝套件的子圖，哪些檔案來自套件、哪些來自放置它的專案，使用者看不出來；有一部分根本找不到。
> 2. 子圖的接腳在畫布上只能新增，不能合併或改名，改了之後放置它的圖也不會跟著改。
> 3. 編輯器的 Problems 同時列出兩個 target 的訊息，不隨 Real | Sim 切換。

## 1. 檔案的來源

### 1.1 現狀

子圖展開後是放置它的圖的一部分。子圖裡的 URI 依**放置它的圖**的專案解析，與子圖檔來自哪裡無關（`fw/src/runtime_dir.cpp` 的 `resolve_uri_path`，`fw/src/sources.cpp:324`）。以 diffbot 的 `systems/diffbot_slam.graph.yaml` 放置 `pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml` 為例：

| 子圖裡的東西 | 實際讀的位置 | 結果 |
|---|---|---|
| block 的程式、型別 | 套件的函式庫（`/opt/ros/humble/lib`） | 正常 |
| `tree: trees/...` | 套件的 `share/orb_slam3_fw/trees/`（`pkg://` 子圖的樹固定讀套件的） | 正常 |
| `config://orb_*.yaml` | diffbot 的 `config/` | 必須手動從 orb 複製過來，否則載入時報 cannot be read |
| `orb_vocabulary://ORBvoc.bin` | diffbot 的 `orb_vocabulary/ORBvoc.bin` | **找不到**，diffbot 沒有這個檔案。orb 的 `.deb` 也沒有安裝它（`share/orb_slam3_fw/` 中沒有 `orb_vocabulary/`）。`fw check` 不檢查 plugin 的檔案，所以通過；真的啟動時 box 會在 configure 失敗。B6 只跑過 `fw check`，沒有跑過 `fw launch`，所以沒發現 |
| `out://`、`state://`、錄製檔 | 放置它的圖的執行期資料夾（見 1.2） | |

編輯器：雙擊外層圖上的實例，專案內的子圖用畫布打開；已安裝套件的子圖用唯讀的文字編輯器打開。畫面上沒有任何地方說明：改這個檔案不會生效，參數要改專案 `config/` 裡的檔案。外層圖上的實例是摺疊的節點，看不到它用了哪些 config 檔。

### 1.2 錄製檔與輸出的位置

執行期資料夾（`out/runs/` 的錄製、`out://`、`state://`）的規則（`resolve_runtime_dir`，生成的 launch 檔中的 `_default_runtime_dir`）：

1. `--runtime-dir` 或 launch 參數 `runtime_dir:=`；
2. 環境變數 `FW_RUNTIME_DIR`；
3. 圖所在的專案是**已安裝的套件**（有 `fw_manifest.json` 而沒有 `CMakeLists.txt`，或資料夾不可寫）時：`~/.local/share/fw/<套件>`；
4. 其他情況：專案本身。

所以 `fw launch systems/diffbot_slam.graph.yaml`、編輯器的 Run，錄製都在 `diffbot_fw/out/runs/`。只有以 `ros2 launch <套件> <圖>.launch.py` 執行時，launch 檔位於 `install/<套件>/share/<套件>/`：這也符合規則 3（colcon 的 `install/` 有 `fw_manifest.json`、沒有 `CMakeLists.txt`），錄製就會跑到 `~/.local/share/fw/<套件>`。從工作區的 `install/` 執行時，這個結果不符合預期。

兩個容器目前都沒有錄製檔，無法確認使用者看到的是哪一種情況。

### 1.3 方案

**A. 修正：讀取的檔案在專案找不到時，退回套件的預設（建議）**

- 實例來自已安裝的套件 P 時，子圖裡讀取用的 URI（`config://`、`data://` 的讀取，以及 plugin 讀的檔案）依序找：
  1. 放置它的專案；
  2. P 的 `share/P/`。
- 寫入（`out://`、`state://`、參數提案）一律寫在放置它的圖的執行期資料夾。
- 這與已安裝的根圖現有的規則一致：`config` 先找執行期資料夾，找不到時讀套件的唯讀預設。
- 效果：
  - 不複製也能執行，用的是套件的預設；
  - 要調參數時，把檔案複製到專案的 `config/`，複製過來的就會蓋過預設。
- 需要的改動：
  - 展開時記下每個實例內部 block 的來源套件（`SubgraphOrigin` 已有 `package`）；
  - `resolve_uri_path` 多帶一個退回用的套件 root；
  - `fw check` 的 config 檢查也套用同一個順序。
  - 專案內的子圖（非 `pkg://`）不受影響。
- orb 那邊要另外修：
  - 把 `orb_vocabulary/ORBvoc.bin` 安裝到 `share/orb_slam3_fw/orb_vocabulary/`；
  - `fw pack` 的內容清單要包含它（46 MB，壓縮後 32 MB，見 §5 待決 3）。

**B. 讓使用者看得出改哪裡會生效**

- **`fw check`**：每個來自套件的實例，各印一則 note，列出它讀的檔案及來源。例如：

  ```text
  note: slam (pkg://orb_slam3_fw/...) reads config://orb_tracking.yaml from orb_slam3_fw's defaults; copy it to config/ to change it
  ```

  `--json` 的 `subgraphs[]` 每個實例加上 `files: [{uri, from: "project"|"package", path}]`。
- **外層圖的實例細節面板**：
  - 加一節「Files」，逐一列出 `config://` 與其他讀取的檔案，標出目前讀的是「this project」還是「orb_slam3_fw default」；
  - 每個檔案可以「Open」；
  - 套件的預設可以「Copy to project」，複製後開啟。
- **打開已安裝的子圖**：
  - 預設改用唯讀的畫布，不再是文字；
  - 上方固定一條說明：「來自套件 orb_slam3_fw（唯讀）。這裡的修改不會生效；參數改專案的 config/，結構要改請 Copy to Project」；
  - 畫布上的 `config://` 節點雙擊時開啟**實際生效**的那個檔案，套件的預設則唯讀開啟，並提供 Copy to project。

**C. 錄到哪裡，要看得到（重點不是位置，而是讓使用者知道它在哪裡）**

現在只有終端機會說明位置：
- 啟動時印 `fw: session …, recording to <dir>`；
- 結束時印 `recorded … in <path>; see it with: fw rec show <name>`。

其他地方都看不到：

| 地方 | 現狀 | 結果 |
|---|---|---|
| viewer 的 Recordings 清單（`viewer/src/recordings_view.ts`） | 只找工作區資料夾的 `out/` | 寫到 `~/.local/share/fw/<套件>` 的錄製**不會出現** |
| `fw rec list / show`（`fw/src/rec.cpp`） | 只找 `<專案>/out/runs`，沒有 `--runtime-dir` | 上面那種錄製，在專案裡執行結束時提示的 `fw rec show <name>` **找不到** |
| viewer 的 Live、編輯器的 Run | box 給 agent 的資訊（`box_up`：box、pid、graph、sha256）沒有錄製的位置 | 執行中看不到它錄到哪裡 |

做法（位置的規則不變）：

1. box 啟動時，把 session 的資料夾（`FW_SESSION` 與執行期資料夾）放進給 agent 的 `hello`，agent 在 `box_up` 轉出。
   - viewer 的 Live 節點顯示「recording to <dir>」，可以直接開啟；
   - 編輯器的 Run 面板同樣顯示，並提供開啟資料夾的連結。
2. viewer 的 Recordings 清單除了工作區的 `out/`，也列出執行期資料夾：
   - `FW_RUNTIME_DIR` 指的資料夾；
   - 工作區裡的套件在 `~/.local/share/fw/<套件>` 的錄製，另外成一組，標明它的路徑。
3. `fw rec`：
   - 依序找 `<專案>/out/runs` 與該專案套件名稱的執行期資料夾；
   - 加上 `--runtime-dir`；
   - 結束時提示的指令要真的找得到那個 session。
4. （可選，§5 待決 4）colcon 開發建置的套件以 `ros2 launch` 執行時，錄製寫回原始的專案：
   - 由 `fw_add_blocks()` 在開發建置時把原始碼資料夾寫進安裝的 `fw_manifest.json`（`source_root`）；
   - 或依 `<工作區>/install/<套件>/share/<套件>` 的路徑推斷。
   - 有了 1 到 3，這一項只是方便，不是必要。

### 1.4 驗證

- 單元：`resolve_uri_path` 加上退回用的套件 root 後，四種情況各一個測試：
  - 專案有檔案；
  - 只有套件有；
  - 兩邊都沒有；
  - 寫入。
- 整合：
  - 在乾淨的容器安裝 orb 的 `.deb`；
  - diffbot 的 `config/` 不放 orb 的檔案，`fw launch systems/diffbot_slam.graph.yaml --target sim` 能啟動，box 不在 configure 失敗；
  - 複製一份 `orb_tracking.yaml` 到 diffbot 並修改，`fw params` 顯示的是專案的值。
- 錄製的位置：
  - 以 `ros2 launch` 執行工作區 `install/` 中的 launch 檔，錄製寫到 `~/.local/share/fw/<套件>`；
  - viewer 的 Recordings 清單列出它，Live 節點在執行中顯示它的路徑；
  - 結束時提示的 `fw rec show <name>` 在專案資料夾裡執行，找得到這個 session。
- e2e：
  - 打開已安裝的子圖時，是唯讀畫布並有說明條；
  - 實例細節面板的 Files 一節有 Copy to project。

## 2. 子圖接腳的編輯

### 2.1 現狀

| 操作 | 畫布 | 說明 |
|---|---|---|
| 把內部的埠開成接腳 | 可以 | 右鍵 **Expose as Sub-graph Port…** |
| 一個輸入接腳接到多個內部的埠 | 可以，但不容易發現 | 從 `port://x` 節點拉線到另一個內部輸入，`to:` 變成清單。Expose 時輸入一個已有的輸入接腳名稱也會併入，但對話框預設提供的是新名稱 |
| 把已有的幾個接腳合成一個 | 不行 | 只能刪掉多餘的 `port://` 節點，再從留下的那個逐一拉線 |
| 接腳改名 | 不行 | 只有內部 block 改名時，`ports:` 的引用會跟著改 |
| 放置它的圖跟著改 | 不行 | 子圖的接腳一改，外層圖連到舊接腳的線就變成錯誤，要逐一自己改 |
| Extract to Subgraph… | 可以 | 每一個內部端點各給一個接腳。同一個外部來源接到三個 block（A6 的 `calib`），就產生三個接腳 |
| 把 `config://` 接腳收進子圖 | 不行 | A6 第 2 步要用文字編輯：刪接腳，把 `config://` 的連線寫進子圖 |
| 多個 config 合成一個對外接腳 | 不行，也不應該 | 一個接腳只有一種型別；orb 的四個 config 是四種參數結構。型別相同的（`orb_tracking.yaml` 給 tracking 與 local_mapping）本來就能共用一個 |

### 2.2 方案

1. **Extract 合併同源的接腳**：
   - 選取範圍外的同一個來源（同一個 `block.port` 或同一個 URI），接到範圍內的多個輸入時，只產生一個接腳，`to:` 列出全部端點，名稱取來源埠的名字。
   - 對 A6 而言，`calib` 會直接是一個接腳。
2. **畫布的接腳操作**：
   - **Merge Ports…**：選取兩個以上型別相同的輸入接腳，問合併後的名稱，寫成一個接腳；
   - **Rename Port…**：`port://` 節點右鍵或 F2；
   - **Expose**：對話框先列出型別相符、可以併入的既有輸入接腳，最後才是新名稱。
3. **外層圖跟著改**：
   - 專案內的子圖改名、合併或刪除接腳時，找出 `graphs/` 與 `systems/` 中放置它的圖；
   - 列出受影響的連線，使用者確認後一起改；
   - 合併時，原本連到被併掉接腳的線：來源相同的刪掉，來源不同的保留並由 `fw check` 指出。
   - 已安裝套件的子圖不能這樣改；套件升級後接腳不見時，`fw check` 的 `subgraph_port` 錯誤附上「可能改名為 …」的建議，依型別與內部端點比對。
4. **`config://` 收進子圖**：
   - `config://` 來的輸入接腳，右鍵 **Keep Inside the Sub-graph**：把 `config://… -> 內部埠` 寫進子圖的 `edges:`，刪掉接腳，並依第 3 點修改外層圖；
   - 反向操作是對子圖內的 `config://` 節點按 Expose。
5. **每個實例自己的 config 資料夾（待決，§5 待決 2）**：
   - 現狀：已安裝的子圖不能修改，它的 `config://` 固定讀放置它的專案的 `config/`。同一個子圖放兩個實例時，兩者讀同一組檔案，**無法各自設定**。
   - 目前只有兩種繞法：
     - 用 Library 的 Copy to Project 把子圖複製進專案，改副本裡的 `config://` 名稱，但之後就與套件的更新脫鉤；
     - 由子圖的作者把參數開成接腳，讓外層圖逐一接線。orb 的子圖沒有這樣做。
   - 實例上寫 `config: <資料夾>`，子圖裡的 `config://x.yaml` 依序找：
     1. `config/<資料夾>/x.yaml`；
     2. `config/x.yaml`；
     3. 套件的預設（§1.3 A）。
   - 這同時解決兩件事：
     - 同一個子圖放兩個實例時，可以各用一組參數；
     - 外層圖可以一眼看出這個實例的參數在哪。
   - 這是「把 config 收成一個對外的設定」的正確形式，不必把不同型別的參數硬合成一個接腳。

### 2.3 驗證

- 單元：
  - Extract 同源合併（A6 的選取範圍產生一個 `calib`）；
  - Merge、Rename、Keep Inside 的文字編輯，保留原文的註解與縮排；
  - 外層圖連線的改寫。
- e2e：在子圖畫布合併兩個接腳，外層圖的連線跟著更新，`fw check` 通過。
- `config:`（若採用）：
  - 解析與退回的順序；
  - 兩個實例讀到不同的值；
  - `fw check --json` 的 `files` 反映實際讀的檔案。

## 3. 檢查的 target 跟著 Real | Sim

### 3.1 現狀

- 編輯器執行 `fw check --json`，不帶 `--target`，所以兩個 target 都檢查。
- Problems 與畫布上的標記列出全部訊息，與標題列的 Real | Sim 無關。
- 已有的部分：
  - `b77671c` 起，只有一個 target 才有的訊息會在文字前標 `real target:` 或 `sim target:`；
  - 但 JSON 裡沒有結構化的欄位，編輯器沒辦法據此篩選。
- 結果：`diffbot_slam` 切到 Sim 時，仍然顯示 real target 的 6 則訊息（感測器只在世界裡，real 下沒有輸入）。

### 3.2 方案

1. **`fw check --json`**：
   - 每筆診斷加上 `targets: ["real"] | ["sim"] | ["real","sim"]`；
   - 文字的前綴保留給命令列。
   - 只跑一次（兩個 target 都檢查），編輯器不必多啟動一個行程。
2. **編輯器**：
   - Problems 與畫布標記只顯示目前 target 的診斷，以及兩者都有的；
   - Real | Sim 切換鈕上，另一個 target 有錯誤時顯示數字，例如 `Real ⚠2`，滑鼠移上去說明「切到 Real 才會看到」，避免把問題完全藏起來。
3. **沒有 sim target 的圖**：不變，只有 real。
4. **只在模擬中執行的系統**（待決，§5 待決 1）：
   - 圖的頂層可以寫 `targets: [sim]`；
   - `fw check` 不檢查 real target，`fw launch --target real` 拒絕，編輯器隱藏 Real；
   - `diffbot_slam` 這種感測器只在世界中的系統適用。

### 3.3 驗證

- `check_fw_check_json.py`：
  - 只在 real 的、只在 sim 的、兩者都有的訊息，`targets` 各自正確；
  - 舊欄位不變。
- 編輯器單元測試：依 target 篩選，以及切換鈕上的計數。
- e2e：打開一張 real 有錯、sim 無錯的圖：
  - 在 Real 時 Problems 有那則錯誤；
  - 切到 Sim 後消失，切換鈕顯示 `Real ⚠1`。

## 4. 分期

| 階段 | 內容 | 涉及 |
|---|---|---|
| 1 | §1.3 A：套件預設的退回，orb 安裝詞彙檔。這是目前 `diffbot_slam` 啟動會失敗的根因，先做 | fw `runtime_dir`、`sources`、`graph_file`；orb 的 CMake |
| 2 | §3 全部（若決定採用 `targets: [sim]`，一併做） | fw `check`；editor |
| 3 | §1.3 B：`fw check` 的 note、`files` 欄位、實例的 Files 面板、已安裝子圖的唯讀畫布與說明條 | fw `check`；editor |
| 4 | §2.2 第 1 至 4 點：Extract 同源合併、Merge／Rename、外層圖跟著改、Keep Inside | editor |
| 5 | §1.3 C 第 1 至 3 點：錄製位置在 viewer、Run、`fw rec` 都看得到 | fw `agent`、`rec`；viewer；editor |
| 6 | §2.2 第 5 點實例的 `config:`；§1.3 C 第 4 點（依待決結果） | fw；editor |

每個階段都：
- 寫回 `fw/docs/`（中英文）對應的頁面：`graph-file.md` 的子圖一節、`files.md`、`params.md`、`commands.md`，以及 A6、B6 教學；
- 完成後跑全套 ctest 與編輯器 e2e。

## 5. 待決

1. 圖的頂層 `targets: [sim]`（§3.2 第 4 點）：要不要加。
   - 不加：`diffbot_slam` 在 Real 下一直有錯誤，只能靠篩選隱藏。
2. 實例的 `config: <資料夾>`（§2.2 第 5 點）：要不要做。
   - 不做：同一個子圖的多個實例只能共用一組參數。
3. orb 的 `ORBvoc.bin`（46 MB，壓縮後 32 MB）要不要隨 `.deb` 安裝，有兩種做法：
   - 隨 `.deb` 安裝：開箱即用；
   - 改成由使用者下載到專案：`.deb` 保持小，但 §1.3 A 的退回對它無效，需要在說明文件寫清楚。
4. §1.3 C 第 4 點：要不要讓 colcon 開發建置的錄製寫回原始的專案。有了第 1 至 3 點，不做也找得到錄製。要做的話，二選一：
   - `fw_manifest.json` 加 `source_root`；
   - 依路徑推斷。
