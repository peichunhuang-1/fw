# 子圖後續：參數與檔案的來源、接腳的編輯、檢查的 target、錄製的管理

> 狀態：2026-12-07 定案（待決事項已決定，見 §6）；第 1 至 4 階段已完成（§5；第 2 階段與本節的差異見 §1.5，第 3 階段見 §3.4，第 4 階段見 §4.4）。承接 [UX 與打包計畫](2026-12-03-plan-ux-and-packaging.md) 的子圖（§2）。本計畫處理使用 `orb_slam3_fw` 與 `diffbot_fw` 時發現的四件事：
>
> 1. 已安裝套件的子圖，哪些檔案來自套件、哪些來自放置它的專案，使用者看不出來，有一部分根本找不到。同一個子圖的兩個實例也無法用不同的參數。
> 2. 子圖的接腳在畫布上只能新增，不能合併或改名；改了之後，放置它的圖也不會跟著改。
> 3. 編輯器的 Problems 同時列出兩個 target 的訊息，不隨 Real | Sim 切換。
> 4. 錄製檔可能寫在專案以外的地方，viewer 與 `fw rec` 看不到，也沒有地方可以整理。

## 1. 參數與檔案的來源

### 1.1 現狀

子圖展開後是放置它的圖的一部分。子圖裡的 URI 依**放置它的圖**的專案解析，與子圖檔來自哪裡無關（`fw/src/runtime_dir.cpp` 的 `resolve_uri_path`，`fw/src/sources.cpp:324`）。以 diffbot 的 `systems/diffbot_slam.graph.yaml` 放置 `pkg://orb_slam3_fw/stereo_inertial_slam.subgraph.yaml` 為例：

| 子圖裡的東西 | 實際讀的位置 | 結果 |
|---|---|---|
| block 的程式、型別 | 套件的函式庫（`/opt/ros/humble/lib`） | 正常 |
| `tree: trees/...` | 套件的 `share/orb_slam3_fw/trees/`（`pkg://` 子圖的樹固定讀套件的） | 正常 |
| `config://orb_*.yaml` | diffbot 的 `config/` | 必須手動從 orb 複製過來，否則載入時報 cannot be read |
| `orb_vocabulary://ORBvoc.bin` | diffbot 的 `orb_vocabulary/ORBvoc.bin` | **找不到**。diffbot 沒有這個檔案，orb 的 `.deb` 也沒有安裝它（`share/orb_slam3_fw/` 中沒有 `orb_vocabulary/`）。`fw check` 不檢查 plugin 的檔案，所以通過；真的啟動時，box 會在 configure 失敗。B6 只跑過 `fw check`，沒有跑過 `fw launch`，所以沒發現 |
| `out://`、`state://`、錄製檔 | 放置它的圖的執行期資料夾（見 §4） | |

參數方面：
- 已安裝的子圖不能修改，它的 `config://` 固定讀放置它的專案的 `config/`。
- 同一個子圖放兩個實例時，兩者讀同一組檔案，**無法各自設定**。
- 目前只有兩種繞法：
  - 用 Library 的 Copy to Project 把子圖複製進專案，再改副本裡的 `config://` 名稱，但之後就與套件的更新脫鉤；
  - 由子圖的作者把每個參數埠開成接腳，讓外層圖逐一接線。orb 的子圖沒有這樣做。

編輯器：
- 雙擊外層圖上的實例：專案內的子圖用畫布打開，已安裝套件的子圖用唯讀的文字編輯器打開。
- 畫面上沒有任何地方說明：改這個檔案不會生效，以及參數要在哪裡改。
- 外層圖上的實例是摺疊的節點，看不到它用了哪些 config 檔。

### 1.2 原則

子圖的參數只有兩層，使用者只需要知道一件事：**要改參數，就接上實例的 `config` 接腳，改那個檔案**。

| 層 | 已安裝套件的子圖 | 專案內的子圖 |
|---|---|---|
| 預設 | 子圖裡寫的 `config://`，讀**套件自己的** `share/<套件>/config/`（唯讀） | 子圖裡寫的 `config://`，讀專案的 `config/`（與現在相同） |
| 覆寫 | 外層圖接到實例 `config` 接腳的檔案（§1.3 B），只寫要改的參數 | 同左 |

不再需要把套件的 config 複製到專案，也不提供 Copy to Project 這條路。已安裝的子圖不再讀放置它的專案的 `config/<同名檔>`：這種「同名就悄悄蓋過」的規則正是使用者分不清哪裡會生效的原因。

### 1.3 方案

**A. 已安裝的子圖讀自己套件的檔案**

- 「已安裝的子圖」指以 `pkg://P/...` 放置、且 P 不是放置它的專案本身的子圖。以 `pkg://` 指向自己的套件時，當作專案內的子圖，否則改了原始碼的 config 要重新建置才會生效。
- 實例來自已安裝的套件 P 時：
  - `config://`：只讀 P 的 `share/P/config/`（唯讀的預設）；要改的值寫在覆寫檔（B）。
  - `data://` 與 plugin 讀的檔案（例如 `orb_vocabulary://`）：先找放置它的圖的執行期資料夾，再找 P 的 `share/P/`。這與已安裝的根圖現在的規則（`resolve_uri_path`：先執行期資料夾、再套件）相同；`store:` 在結束時寫回執行期資料夾，下次啟動讀到的是寫回的那一份，而不是套件的初始檔。
  - 寫入（`out://`、`state://`、`data://` 的寫回）寫在放置它的圖的執行期資料夾。
  - 參數：未確認的修改與提案照現在的規則暫存在執行期資料夾的 `.fw/pending/`，`fw params commit` 寫進覆寫檔（B）。
- 需要的改動：
  - 展開時記下每個實例內部 block 的來源套件（`SubgraphOrigin` 已有 `package`）；
  - `resolve_uri_path` 對這些 block 以 P 的 share 為退回的唯讀 root（`config://` 則只用它）；
  - `fw check` 的 config 檢查也套用同一個規則。
- plugin 讀的套件自有檔案（例如 orb 的詞彙檔）由專案自己在 `CMakeLists.txt` 以一般的 `install()` 安裝到 `share/<套件>/<scheme>/`；`fw pack` 打包的是暫存安裝的內容，所以會一起進 `.deb`。`fw/docs` 的 plugin 一節寫明這個慣例（§6 決定 3）。
- orb：`CMakeLists.txt` 加上 `install(FILES orb_vocabulary/ORBvoc.bin DESTINATION share/${PROJECT_NAME}/orb_vocabulary)`，與本階段一起做。
- 移轉：diffbot 的 `config/orb_*.yaml` 改為一個覆寫檔 `config/slam.yaml`，只留與 orb 預設不同的值。

**B. 實例的 `config` 接腳：一個覆寫檔**

- 每個子圖實例都有一個內建的輸入接腳 `config`。
  - 子圖不能自己宣告名為 `config` 的接腳（`fw check` 報錯）。
  - 只能由 `config://` 接入，可以帶片段，所以整個系統也可以只用一個檔案：

    ```yaml
    edges:
      - config://slam_left.yaml        -> slam_left.config
      - config://robot.yaml#/slam_right -> slam_right.config
    ```

- 覆寫檔的格式：最上層的鍵是子圖讀的 config 檔，寫法與子圖裡的 `config://` 相同（含 `.yaml`）；值是要覆寫的部分。

  ```yaml
  orb_extractor.yaml:
    nfeatures: 1500
  orb_tracking.yaml:
    thFarPoints: 20
  ```

  - 巢狀的子圖以實例名稱為前綴：`d/drive.yaml:`。
  - 選這種寫法而不是 `/orb_extractor/...`：鍵與子圖裡的 URI 一一對應，子資料夾（`sensors/lidar.yaml`）也不會混淆。
  - 鍵裡的 `/` 在參數的路徑（`#/a/b`，JSON Pointer）中要寫成 `~1`（`param_pointer` 已支援），手寫不便。所以 `fw params` 與編輯器不用覆寫檔的路徑指定參數，而是以實例與子圖裡的 URI 指定（見「執行中」）。
- 合併規則：
  - map 逐鍵深合併，純量與清單整個取代；
  - 覆寫檔沒寫的參數用預設；
  - 子圖裡的 `config://x.yaml#/片段`：先合併整個檔案，再取片段。
- 錯誤（`fw check`，指出覆寫檔的行號）：
  - 最上層的鍵不是這個子圖讀的 config 檔；
  - 寫了參數結構沒有的欄位（拼錯時不會被悄悄忽略）；
  - 型別不符。
- 沒有接 `config` 時，行為與現在相同，只讀預設。
- 與現有規則的關係：
  - 「同一個 URI（含片段）只能對應一種型別」（[參數](../../fw/docs/concepts/params.md)）：接到 `config` 接腳的 URI 不是某一種參數結構，因此它不能同時接到 block 的埠。同一個子圖的多個實例可以共用同一個覆寫的 URI；不同的子圖要共用一個檔案時，以片段分開（`#/slam_left`）。
  - 子圖的作者把某個參數埠開成資料接腳（`ports.inputs`）時，那個埠由外層圖接的檔案整份提供，不受覆寫檔影響；覆寫只作用在子圖裡寫的 `config://` 連線上。
- 執行中：
  - 覆寫檔與預設檔都熱更新，規則與一般的 config 相同（[參數](../../fw/docs/concepts/params.md)）。
  - `fw params set` 以實例與子圖裡的 URI 指定參數：`fw params set slam_left:'config://orb_tracking.yaml#/thFarPoints' 25`；`fw params diff` 列出時也用這個寫法。
  - 實例接了 `config` 時，`commit` 寫進覆寫檔，預設檔不變。
  - 沒接 `config` 時：
    - 專案內的子圖：寫進預設檔（就是專案的 config），與現在相同；
    - 已安裝的子圖：預設檔是唯讀的，`commit` 拒絕並說明要先接 `config`；子圖內有參數提案（連到 `config://` 的輸出）而實例沒接 `config` 時，`fw check` 警告。
- 實作要點：
  - 現在一個 config plugin 實例以 URI 為名（框架計畫 §4.8「執行期形式」：每個 (URI, 行程框) 一個節點，多框時為 `URI@框名`），同一個預設檔只有一份。加了覆寫之後，接了 `config` 的實例各自有一個 plugin 實例，名稱是 `<實例>:<URI>`（例如 `slam_left:config://orb_tracking.yaml`），與 `fw params` 的寫法一致；統計、健康狀態與 `fw params` 都用這個名稱。這條規則要寫回 §4.8。
  - config plugin 已有在檔案內容上套用未提交變更的機制（`config_plugin.cpp` 的 `effective()`），覆寫是在那之前再合併一層。
  - 讀取的順序：預設檔 → 覆寫檔 → 執行中未提交的變更。
- 編輯器：
  - 實例節點固定顯示 `config` 接腳，樣式與資料接腳區分。
  - 右鍵或雙擊未接的 `config` 接腳 → **Create Config Overrides…**：
    - 寫出 `config/<實例>.yaml` 並接上；這個檔名已經存在時，問使用者要用的名稱（預設 `config/<實例>_overrides.yaml`）；
    - 內容列出這個子圖讀的每一個 config 檔與其中每一個參數，全部是註解，附上預設值、單位與說明（`params_template.ts` 的格式）。
    - 使用者取消某一行的註解，就是覆寫那個參數。這就是發現「有哪些參數可以調」的入口，取代 Copy to Project。
  - 雙擊已接的 `config` 接腳或 `config://` 節點，開啟覆寫檔。
- 子圖檔本身：
  - 已安裝的子圖用唯讀的畫布打開，不再是文字；
  - 上方固定一條說明：「來自套件 orb_slam3_fw（唯讀）；參數要改，請在放置它的圖接上實例的 config 接腳」；
  - 畫布上的 `config://` 節點唯讀開啟套件的預設。
- `fw check`：
  - `--json` 的 `subgraphs[]` 每個實例加上 `config: { overrides: "config://slam_left.yaml", files: [{uri, default_path, overridden_keys: [...]}] }`；
  - 編輯器在實例的細節面板列出這些檔案，以及每個檔案被覆寫的參數。

**C. 執行中看得到錄到哪裡**

- 現在只有終端機會說明位置：
  - 啟動時印 `fw: session …, recording to <dir>`；
  - 結束時印 `recorded … in <path>; see it with: fw rec show <name>`。
- box 給 agent 的資訊（`box_up`：box、pid、graph、sha256）沒有錄製的位置。改法：box 啟動時把 session 的資料夾（`FW_SESSION` 與執行期資料夾）放進給 agent 的 `hello`，agent 在 `box_up` 轉出。
  - viewer 的 Live 節點顯示「recording to <dir>」，可以直接開啟；
  - 編輯器的 Run 面板同樣顯示，並提供開啟資料夾的連結。
- 錄製的列出與整理見 §4。

### 1.4 驗證

- 單元：
  - 已安裝子圖的 `config://`、`data://`、plugin 的檔案讀套件的 share；寫入寫到執行期資料夾；
  - 覆寫的合併：深合併、清單取代、片段；
  - 錯誤：未知的檔案鍵、未知的欄位、型別不符，各有行號。
- 兩個實例：
  - 同一個子圖放兩次，各接不同的覆寫檔，兩者讀到不同的值；
  - 沒有覆寫的參數兩者相同。
- 參數：
  - 熱更新：改覆寫檔，下一次呼叫生效；
  - `fw params set/commit` 寫進覆寫檔，預設檔不變；
  - 提案寫進覆寫檔。
- 整合：
  - 在乾淨的容器安裝 orb 的 `.deb`；
  - diffbot 不放任何 orb 的 config，`fw launch systems/diffbot_slam.graph.yaml --target sim` 能啟動，box 不在 configure 失敗；
  - 接上 `config/slam.yaml` 覆寫一個值，`fw params` 顯示覆寫後的值。
- e2e：
  - Create Config Overrides… 寫出的檔案列出全部參數並已接上；
  - 打開已安裝的子圖時是唯讀畫布並有說明條；
  - 執行中 Live 與 Run 面板顯示錄製的資料夾。

### 1.5 第 2 階段的實作與上文的差異（2026-12-07）

- `config` 接腳只在最外層的實例上；巢狀實例的 `config` 接腳是錯誤（`subgraph_port`），巢狀子圖的檔案以 `<實例>/<檔>` 寫在最外層實例的覆寫檔裡。
- Create Config Overrides… 的範本以預設檔的內容逐行加註解列出，不用 `params_template` 的格式：預設檔就是實例讀到的值，且不必為每個檔案找出參數結構；單位與說明要看預設檔本身的註解。
- `fw params` 只有 `set` 接受 `<實例>:'config://…'`；`diff`、`commit`、`discard` 以覆寫檔本身指定，`diff` 列出的鍵是覆寫檔裡的路徑（`/orb_extractor.yaml/nfeatures`），不是實例的寫法。
- 唯讀畫布上雙擊 `config://` 節點，以一般的文字分頁開啟套件安裝的預設檔（安裝的資料夾通常不可寫）。
- diffbot：第 1 階段已刪除與 orb 預設相同的 `config/orb_*.yaml`，沒有要遷移的值，因此不另加覆寫檔；B6.3 說明如何以 `config/slam.yaml` 覆寫。
- §1.4 的整合項目（乾淨容器安裝 orb 的 `.deb`、以 `config/slam.yaml` 啟動 `diffbot_slam`）本階段未跑；單元、兩個實例、熱更新、`fw params` 與 e2e（Create Config Overrides…、唯讀畫布）已有測試。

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
| 參數改由外層決定 | 只能逐一開接腳 | 改由實例的 `config` 接腳處理（§1.3 B），不再需要把參數開成資料接腳 |

### 2.2 方案

1. **Extract 合併同源的接腳**：
   - 選取範圍外的同一個來源（同一個 `block.port`），接到範圍內的多個輸入時，只產生一個接腳，`to:` 列出全部端點，名稱取來源埠的名字。
   - 對 A6 而言，`calib` 會直接是一個接腳。
2. **Extract 時 `config://` 留在子圖裡**：
   - 跨出範圍的 `config://` 連線不再變成接腳，而是原樣寫進子圖的 `edges:`。專案內的子圖讀的就是專案的 `config/`，所以讀到的檔案與 Extract 之前相同，不必再產生覆寫。
   - A6 的第 2 步因此不必再用文字編輯。
3. **畫布的接腳操作**：
   - **Merge Ports…**：選取兩個以上型別相同的輸入接腳，問合併後的名稱，寫成一個接腳；
   - **Rename Port…**：`port://` 節點右鍵或 F2；
   - **Expose**：對話框先列出型別相符、可以併入的既有輸入接腳，最後才是新名稱。
4. **外層圖跟著改**：
   - 專案內的子圖改名、合併或刪除接腳時，找出 `graphs/` 與 `systems/` 中放置它的圖，列出受影響的連線，使用者確認後一起改。
   - 合併時，原本連到被併掉接腳的線：來源相同的刪掉，來源不同的保留，並由 `fw check` 指出。
   - 已安裝套件的子圖不能這樣改。套件升級後接腳不見時，`fw check` 的 `subgraph_port` 錯誤附上「可能改名為 …」的建議，依型別與內部端點比對。
5. **子圖內的 `config://` 節點**：右鍵 **Expose** 不再提供（參數由 `config` 接腳覆寫）。已經開成接腳的 `config://`，右鍵 **Keep Inside the Sub-graph** 把它收回子圖，並依第 4 點修改外層圖。

### 2.3 驗證

- 單元：
  - Extract 同源合併（A6 的選取範圍產生一個 `calib`）；
  - Extract 時 `config://` 留在子圖；
  - Merge、Rename、Keep Inside 的文字編輯，保留原文的註解與縮排；
  - 外層圖連線的改寫。
- e2e：在子圖畫布合併兩個接腳，外層圖的連線跟著更新，`fw check` 通過。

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
   - 文字的前綴（`real target:`、`sim target:`）只保留給命令列；`--json` 的 `message` 不帶前綴，由 `targets` 表示，免得編輯器篩選後還顯示多餘的前綴。
   - 只跑一次（兩個 target 都檢查），編輯器不必多啟動一個行程。
2. **編輯器**：
   - Problems 與畫布標記只顯示目前 target 的診斷，以及兩者都有的；
   - Real | Sim 切換鈕上，另一個 target 有錯誤時顯示數字，例如 `Real ⚠2`，滑鼠移上去說明「切到 Real 才會看到」，避免把問題完全藏起來。
3. **沒有 sim target 的圖**：不變，只有 real。
4. **只在模擬中執行的系統**：不另加圖的 `targets: [sim]`（§6 決定 1）。`diffbot_slam` 在 real target 下確實有錯誤，切到 Sim 時看不到就夠了。

### 3.3 驗證

- `check_fw_check_json.py`：
  - 只在 real 的、只在 sim 的、兩者都有的訊息，`targets` 各自正確；
  - 舊欄位不變。
- 編輯器單元測試：依 target 篩選，以及切換鈕上的計數。
- e2e：打開一張 real 有錯、sim 無錯的圖：
  - 在 Real 時 Problems 有那則錯誤；
  - 切到 Sim 後消失，切換鈕顯示 `Real ⚠1`。

### 3.4 實作（2026-12-07）

- 依上文實作：`fw check --json` 每筆診斷有 `targets`，命令列仍加前綴；編輯器的 Problems、樹檔的診斷與畫布標示只列目前 target 的，切換鈕另一側顯示 `⚠N`。
- 補充：在 `fw check` 沒有檢查的 target 下（還沒選機器人的圖切到 Sim，`targets_checked` 只有 `real`），全部顯示，不計數。只在載入前就發現的訊息（解析錯誤等）`targets` 為全部檢查了的 target。
- 測試在 `check_fw_sim.py`（只 real、只 sim、兩者、`--target`）與 `check_fw_check_json.py`，而不是只在後者：後者的圖沒有 sim target。

## 4. viewer：錄製的總管

### 4.1 現狀

執行期資料夾（`out/runs/` 的錄製、`out://`、`state://`）的規則（`resolve_runtime_dir`，以及生成的 launch 檔中的 `_default_runtime_dir`），依序取第一個成立的：

1. `--runtime-dir` 或 launch 參數 `runtime_dir:=`；
2. 環境變數 `FW_RUNTIME_DIR`；
3. 圖所在的專案是**已安裝的套件**（有 `fw_manifest.json` 而沒有 `CMakeLists.txt`，或資料夾不可寫）時：`~/.local/share/fw/<套件>`；
4. 其他情況：專案本身。

所以：
- `fw launch <專案的圖>` 與編輯器的 Run，錄在專案的 `out/runs/`。
- `ros2 launch <套件> <圖>.launch.py`：執行的是 `install/<套件>/share/<套件>/` 中的副本，符合規則 3，錄在 `~/.local/share/fw/<套件>`。

| 地方 | 能做的 | 缺的 |
|---|---|---|
| viewer 的 Recordings 清單（`viewer/src/recordings_view.ts`） | 列出工作區 `out/` 的 session 與零散的檔案；開啟 session、開啟檔案、看執行中的圖 | 只找工作區的 `out/`，寫到 `~/.local/share/fw/` 的錄製**不會出現**；不能改名、刪除、加註記、救回 |
| `fw rec`（`fw/src/rec.cpp`） | `list`、`show`、`note`、`recover`、`rm` | 只找 `<專案>/out/runs`，沒有 `--runtime-dir`。上面那種錄製，結束時提示的 `fw rec show <name>` **找不到**；沒有改名 |

### 4.2 方案

位置的規則不變；重點是每一份錄製都看得到、也管得到。

1. **一個實作**：
   - 列出與整理都由 `fw rec` 做，viewer 呼叫 `fw rec … --json`，命令列與 viewer 的結果一致。
2. **`fw rec` 找得到每一份錄製**：
   - `list` 依序找：
     - 專案的 `out/runs`；
     - `FW_RUNTIME_DIR`；
     - `~/.local/share/fw/<專案的套件名稱>`。
   - `--all` 列出 `~/.local/share/fw/` 底下所有套件的錄製；`--runtime-dir <dir>` 指定另一個資料夾；
   - 每個 session 帶 `location`。
   - 結束時印出的 `fw rec show <name>` 在專案資料夾執行時，一定找得到那個 session。
3. **`fw rec mv <session> <新名稱>`**：改 session 資料夾的名稱。
   - 正在錄製的 session（agent 回報它在執行中，或資料夾裡有 `.partial`）拒絕改名與刪除；
   - 名稱不能與同一個位置的另一個 session 相同。
   - session 屬於哪張圖，現在先看錄製檔附帶的圖檔（`graph/` 附件），沒有時才從資料夾名稱 `YYYYmmdd-HHMMSS_<圖>` 推斷（`rec.cpp`）。改名後，沒有附件的 session 會推斷錯，`--graph` 篩選也就失準。所以 `mv` 在改名前，把圖名與開始時間寫進 session 的 `session.yaml`；`fw rec` 讀 session 時，先讀它，再看附件，最後才從資料夾名稱推斷。
4. **viewer 的 Recordings 清單**：
   - 依位置分組：每個工作區資料夾、`FW_RUNTIME_DIR`、`~/.local/share/fw/<套件>`，組名顯示完整路徑；
   - 每個 session 顯示圖、開始時間、長度、大小、註記的第一行，以及是否異常結束（可 recover）；
   - 右鍵：
     - **Rename…**（`fw rec mv`）；
     - **Delete**（`fw rec rm`，確認後直接刪除，不經垃圾桶；可多選）；
     - **Add Note…**（`fw rec note`）；
     - **Recover**（`fw rec recover`，只在異常結束時出現）；
     - **Reveal in Finder / File Explorer**、**Copy Path**。
   - 執行中的 Live 節點顯示錄製的資料夾（§1.3 C），結束後自動出現在清單裡，不必按 Refresh。
5. **零散的錄製檔**（`out://` 寫出的 `.mcap`，不在 session 裡）：照樣列出，可以改名、刪除，開啟方式與現在相同。

### 4.3 驗證

- `check_fw_rec.py`：
  - 三個位置各放一個 session，`fw rec list --json` 都列出且 `location` 正確；
  - `mv` 後 `show` 用新名稱找得到；
  - 正在錄製的 session 拒絕 `mv` 與 `rm`；
  - 結束時提示的指令找得到 session。
- viewer 單元測試：分組、項目的欄位、右鍵選單依狀態出現。
- e2e：
  - 以 `ros2 launch` 執行工作區 `install/` 中的 launch 檔，錄製出現在 `~/.local/share/fw/<套件>` 一組；
  - 改名、加註記、刪除後，清單與 `fw rec list` 一致。

### 4.4 實作與上文的差異（2026-12-07）

- **viewer 與 fw**（2026-12-07 決定）：viewer 原本不需要 fw，只裝 viewer 的機器也能看錄製。因此找得到 fw 時（視窗的 `PATH`，或工作區資料夾的 setup script，即 `fw.setupScript`）以 `fw rec` 列出與整理；找不到時退回自己讀工作區的 `out/`，只能開啟。兩邊都讀 `session.yaml`。
- 錄製中的判定只看 `.partial` 是否被寫入的行程鎖住（`fw rec` 原有的判定），不看 agent；異常結束而留下 `.partial` 的 session 可以改名與刪除。
- `session.yaml` 只有 `graph:` 與 `start:`（epoch 秒）兩行，由 `fw rec mv` 第一次改名時寫入。
- 錄製的資料夾：box 只在有 `FW_SESSION`（由 launch 檔啟動）時告訴 agent；單獨執行的 `fw_container` 在錄製時才建立 session，不回報。編輯器工具列顯示 `● <session>`，按下在檔案管理員中開啟；viewer 的 Live 節點在說明與提示中顯示。
- 修正：box 原本以專案根目錄檢查 `FW_SESSION` 的資料夾，錄製檔卻寫在執行期資料夾；以 `ros2 launch` 執行已安裝的套件時找不到 launch 檔建立的資料夾，不會錄製。現在兩者都用執行期資料夾。
- 驗證：三個位置、`mv`、錄製中拒絕 `mv`／`rm` 在 `check_fw_job.py`（以真的 session 複製到 `FW_RUNTIME_DIR` 與 `XDG_DATA_HOME` 下），沒有另寫 `check_fw_rec.py`；viewer 的 e2e 以真的 fw 改名、加註記、刪除。以 `ros2 launch` 執行 `install/` 中 launch 檔的 e2e 沒有做，分組由單元測試涵蓋。

## 5. 分期

| 階段 | 內容 | 涉及 |
|---|---|---|
| 1（完成） | §1.3 A：已安裝的子圖讀自己套件的檔案；orb 安裝詞彙檔。這是目前 `diffbot_slam` 啟動會失敗的根因，先做。§6.1：子圖裡寫入的 URI 依實例分開。diffbot 刪除與 orb 預設相同的 `config/orb_*.yaml` | fw `runtime_dir`、`sources`、`graph_file`；orb 的 CMake；diffbot |
| 2（完成） | §1.3 B：實例的 `config` 接腳與覆寫檔（fw 的解析、合併、檢查、`fw params`；編輯器的接腳、Create Config Overrides…、唯讀畫布）；diffbot 改用覆寫檔 | fw `graph_file`、`config_plugin`、`check`、`params`；editor；diffbot |
| 3（完成） | §3 第 1 至 3 點 | fw `check`；editor |
| 4（完成） | §4 與 §1.3 C：`fw rec` 找得到每一份錄製、`mv`；viewer 成為錄製的總管；Live 與 Run 顯示錄製的資料夾 | fw `rec`、`agent`；viewer；editor |
| 5 | §2.2：Extract 同源合併、`config://` 留在子圖、Merge／Rename、外層圖跟著改 | editor |

每個階段都：
- 規則寫回框架計畫（`docs/plans/README.md` 的慣例）：
  - §4.8（filesystem 與參數）：已安裝子圖的讀取規則、`config` 接腳與覆寫、plugin 實例的命名；
  - §4.9（編輯器）：Problems 依 target 篩選、實例的 config 接腳、錄製的總管；
  - 錄製與 session 一節：`fw rec` 的位置、`mv`、`session.yaml`。
- 寫回 `fw/docs/`（中英文）對應的頁面：
  - `graph-file.md` 的子圖一節；
  - `files.md`、`params.md`、`recording.md`、`commands.md`；
  - A6、B6 教學（A6 的第 2 步與 B6 的 config 改為覆寫檔）。
- 完成後跑全套 ctest 與編輯器、viewer 的 e2e。

## 6. 決定（2026-12-07）


1. 不加圖的頂層 `targets: [sim]`。Problems 依目前的 target 篩選即可；`diffbot_slam` 在 real target 下確實有錯誤。
2. 已安裝的子圖不再讀放置它的專案的同名 config（§1.2）。尚未部署到其他地方，不需要相容舊專案；本 repo 的範例（diffbot 的 `config/orb_*.yaml` 改為覆寫檔、A6 與 B6 教學）與實作同步改好。
3. 詞彙檔是 orb 的特例：套件要安裝哪些檔案由專案自己在 CMake 寫（`install()`），fw 不另設機制。orb 的安裝於第 1 階段一起改。
4. viewer 的 Delete 在確認後直接刪除，不經垃圾桶。
5. 子圖裡寫入的檔案依實例分開（§6.1 的選項 1）。

### 6.1 子圖裡寫入的檔案，兩個實例會撞在一起（已決定：選項 1）

- 子圖展開時，block、group 與私有資源會加上實例前綴（`slam_left__atlas`），但 URI 不會。
- 同一個子圖放兩個實例時，下列寫入會指向同一個檔案：
  - `out://`：兩個實例寫同一個檔案，內容互相覆蓋；
  - `state://`：互相覆蓋，下次啟動兩者讀到同一份；
  - `store: "data://…"`（私有資源存檔）：結束時後寫的蓋掉先寫的，不會報錯；
  - `fw::File` 的 `read_write`：載入時報錯（「一個檔案只有一個 `read_write` 的使用者」），至少不會悄悄出錯。
- 這與先前 ROS topic 名稱的問題（`3af9061`，改為只能經接腳交給母圖）屬於同一類。orb 的子圖目前沒有這些寫入，所以還沒遇到。
- 選項：
  1. 子圖裡寫入的 URI 自動加上實例的路徑：`out://traj.mcap` 寫到 `out/<實例>/traj.mcap`，`state://`、`data://` 同理；讀取的 `data://` 先找實例的路徑，再找共用的路徑。使用者不必做任何事。
  2. 與 ROS 相同，子圖裡不能寫這些 URI，只能經接腳交給母圖，由母圖決定檔名。規則一致，但子圖的作者與使用者都要多接線。
  3. 維持現狀，只在 `fw check` 發現兩個實例寫同一個檔案時報錯。
- 決定選項 1，於第 1 階段實作：
  - `out://`、`state://`、`data://` 寫到 `<前綴>/<實例>/…`（巢狀時 `<前綴>/<實例>/<實例>/…`）；讀取的 `data://` 先找實例的檔案，再找共用的 `data/…`，已安裝的子圖最後找 `share/P/data/…`。
  - 子圖私有資源的 `store:` 與 `plugin:`（`data://`）在第一次使用時由共用的檔案複製一份到實例的路徑（與已安裝的根圖在執行期資料夾的複製相同）。
  - plugin 實例的名稱：實例自己的 URI 為 `<實例>:<URI>`（巢狀以 `__` 相連，與 block 的展開名稱一致）；已安裝的子圖中其他檔案為 `<套件>:<URI>`，同一個套件的實例共用一個（例如詞彙檔只載入一次）。§1.3 B 的覆寫（`<實例>:config://…`）沿用同一個寫法。
