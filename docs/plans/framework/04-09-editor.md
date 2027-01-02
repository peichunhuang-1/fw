# 4.9 components：圖形化編輯器

> fw 框架計畫 · [目錄](README.md)

- 讀取 **manifest（JSON）** 取得所有可用 driver、algorithm、filesystem 項目、共享資源及其埠與參數
- 拖拉 block、拉線連接埠；型別不符時即時提示
- **行程框**：同一框內的 block 由同一個 `fw_container` 執行（框架直接傳遞、零複製）；跨框連線標示為「會序列化」
- 檢查規則以附錄 C 為準，`fw_container` 載入時做同一套檢查；編輯器另顯示各處理函式的 `USES` / `EMITS`
- 指定哪些輸出要暴露給 transport 層
- **產出**：圖描述檔 + ROS 2 launch 檔（每個行程框一個 `fw_container` 行程；不含 `fw_agent`，由容器確保它在跑，§4.11；不含參數值），改圖不需重新編譯
- 可將行程框「凍結」為編譯期融合（§4.10 B；未實作，§8）
- **替換 block**：埠名稱與型別相容時一鍵替換（例如相機 driver ↔ mcap driver），live 與重播版各存一份圖描述檔，不做圖檔繼承
- 「未儲存的參數變更」面板（§4.8）
- 支援為尚未存在的 block 產生原始檔骨架（`.cpp`，含註冊巨集），使用者只填函式本體；既有檔案不覆蓋

manifest 產生方式：提供 `fw manifest` 工具，載入所有 `.so` 後輸出 registry 內容；建置時亦自動輸出 manifest JSON（由 `fw_add_blocks()` 安裝至 `share/<pkg>/fw_manifest.json`，見 §5「專案結構」）。只能在特定平台編譯的 block（如僅有 arm64 版 SDK 的 driver）不會出現在其他平台的建置中，編輯器的 extension host 跑在目標機器上（見下），直接以 `fw manifest` 讀取該機器的 manifest。

## VS Code extension 架構（M6 定案）

編輯器是 VS Code extension（`fw/editor/`，TypeScript + React Flow），不做獨立網頁版。遠端一律經 VS Code Remote（SSH / Dev Container），框架不開任何網路連接埠。

```
webview（React Flow，畫面）
   ⇅ postMessage
extension host（Node；extensionKind: workspace，跑在專案所在的機器或容器內）
   ├ unix socket（§4.11 現有協定）⇄ fw_agent ⇄ fw_container
   └ 子行程：fw check --json、fw manifest、fw launch
```

- **圖檔**：以 `CustomTextEditor` 開啟 `*.graph.yaml`，文件即真值；復原、未存標記、存檔、外部變更偵測由 VS Code 處理。改圖以 JS `yaml` 的 Document API 轉成文字編輯，保留註解與順序
- **版面**：節點座標存於版面檔（`foo.graph.yaml` 對應 `foo.graph.layout.json`，內容為 `{ "version": 1, "nodes": { 名稱: {x, y} } }`，鍵排序、座標取整數，git diff 乾淨；建議納入版本控制），不進圖檔（hash 與未知鍵檢查不受影響）；版面檔遺失或對不上時自動排版，不是錯誤（S4 定案）
  - 拖完節點就直接寫版面檔，與圖檔的存檔無關（不把內容沒變的圖檔標成未存）；代價是復原不了移動
  - 沒有座標的節點才自動排版；另有「重新排版」按鈕。在畫布上做的第一個改動會把所有節點目前的位置一併寫入，否則新連線會讓自動排的節點跳動；只改文字時維持自動排版
  - 名稱要等圖檔存檔才從版面檔移除，復原刪除或改名時節點回到原位
- **改圖只動相關的行**（S4 定案）：以 Document API 找位置，再對那幾行做文字編輯，不重新輸出整份檔案（`String(doc)` 會破壞對齊），其他行逐字元不變。新連線一律加在 `edges` 尾端、寫成 `- a.out -> b.in`；刪除 `a.out -> [b.x, c.x]` 的其中一條時只移除該目標
- **行程框**（S5 定案）：框的大小由成員（block、資源）的外框算出，不存座標，版面檔格式不變；URI 畫在框外（同一個 URI 可能接到多個框）。只有標題列可以拖動，拖了整框一起移；框內空白處穿透，照常平移畫布
  - 移框：放開時游標落在另一個框裡，就把 block 或資源移到那個框（改圖檔、可復原、不另外確認），拖曳時目標框亮起；拖到空白處只移動位置。跟著 block 的資源不自動搬，違反規則由 `fw check` 報告。復原只放回原來的框，座標不變（移動復原不了）
  - 工具列「New box」新增框，雙擊框名改名，選取標題列按 Delete 刪框及框內的 block、資源與它們的連線和 tap（可復原）。空框畫成佔位框，放在所有框下方；最後一個 block 移走後框仍保留（框上可能有設定）
  - 框的設定（`workers`、`priority` 等）不做表單，以文字編輯
  - 跨框連線畫成虛線，游標移上去顯示會序列化；只比較兩端所在的框，不重寫規則
- **自動排版**（S5 定案）：整張圖由左到右分欄，每個框占一條橫帶（框不重疊），URI 在最上方的橫帶。只有個別節點沒座標時放在該框同一欄的最下面，不保證不重疊。欄內預設照檔案順序，換個順序能減少交叉時才換（依上下游埠的平均高度排序，只動沒座標的節點；有座標的不動，順序只在排版時決定，不存）
- **連線高亮**：游標在節點、埠或連線上時，相關的線加粗顯示在節點之上，其他線變淡；沒有游標時改看選取的節點與連線；埠只帶出自己的線。group 分頁的接腳與 sim 的綁定也是線，規則相同。只影響顯示。沒有相關的線時不變淡，拉新連線時暫停
- **指到哪一條線**（2026-12-25，使用者實測 rc.8 回報線太近時難以選中後調整；圖與樹的資料視圖共用 `edge_pick.tsx`）：React Flow 把滑鼠交給畫在最上面的線，兩條線相距幾 px 時常常不是指著的那條
  - 亮起的是離游標最近的線，點下去選取的就是亮起的那條，兩者不會不同；另一條要近 1 px 以上才換，手抖不會來回跳
  - 線疊在一起時（1.5 px 以內，例如同一個輸出的幾條線剛出埠的一段）沒有哪條比較近：提示寫這是第幾條，在原處再點換下一條，次序固定。不用選單：CAD 工具的做法有輪流選取（Altium）與跳出選單（KiCad）兩種，輪流選取少一步
  - 線可以被指到的寬度，在縮小的畫布上也有螢幕上的 14 px
- **規則標示**（S5 定案）：`fw check` 的結果標到畫布，錯誤紅、警告黃：block、資源與框為外框加數量徽章，連線與埠改變顏色，游標移上去看完整訊息。畫布右上角的按鈕列出所有問題，點項目移到該位置並選取（Problems 面板點進來沒有行號，靠它定位）。經過 URI 的環，URI 那一段的連線在圖內是 plugin 實例的名稱，對不上檔案裡的寫法，不會標出
- **CPU 預算**（S5 定案）：`fw check --json` 輸出 `budget`（`cores`、`cores_declared`、`total`、每框的 `workers` 與 `threads`），前端不重算；框標題顯示執行緒數，工具列顯示 `總數 / cores`，超過標紅，沒寫 `cores` 時註明是本機核心數；圖解析不過（如型別不符）時沒有 `budget`，工具列不顯示
- **詳情面板**（S5 定案）：選取 block 時顯示每個處理函式的觸發埠、`USES`、`EMITS`、`CALLS`、資源，以及 `THREADS`、`reentrant`，資料來自 manifest。圖與樹分頁都收在右上角的 **Details** 列下（`details_fold.tsx`），開頁時收合：點一下只選取，不蓋住要雙擊的東西，列上寫選了什麼；打開後，之後選取的都開著。樹分頁沒有選取時，列上是 tick 與 sync 的設定，點它們的問題時自己打開
- **面板**（S4 定案）：開圖時跑 `fw manifest`，依 package 與種類分組。setup script 或 install 下的 `fw_manifest.json` 變更時重讀 manifest 並重跑 `fw check`；`fw manifest` 失敗時以橫幅說明，畫布照常。`fw_manifest.json` 以每秒比對時間戳記的方式發現（`install/share/*/` 與 `install/*/share/*/`，只看 setup script 所在資料夾），不用 VS Code 的遞迴檔案監看：它在 Linux 容器內不觸發（S6a 發現）；連續兩次相同才算建置結束。manifest 的輸入與輸出埠帶 `generic`（型別為該實例的 `T`），前端據此放行
  - 新 block 看放下的位置（S5）：放在框內進那個框；放在框外時，檔案沒有框就建立 `main`，已有框則詢問新框名稱，取消就不新增。名稱自動產生（`not_1`）；只寫種類鍵，必填項（如 `fw/Compare` 的 `op:`）不猜預設值，由 `fw check` 報告
  - 資源從面板新增，寫入所選框的 `resources:`。URI 不進面板：在埠上按右鍵「連接 URI…」，輸入後寫成連線（URI 節點靠連線存在）
- **埠**（S4 定案）：依 manifest 顯示全部的埠，游標移上去看型別。manifest 裡找不到的 block 只畫連線用到的埠並標示；manifest 沒有、但連線用到的埠照畫並標紅，連線不消失
- **拉線**（S4 定案）：兩端都是具體型別且不同時拒絕並提示兩邊的型別；任一端為泛型即放行。其他規則（如 fan-in）交給 `fw check`
- **刪除與改名**（S4 定案）：Delete 鍵刪除 block、資源或連線，雙擊名稱改名；`edges`、`taps` 與版面一併更新，刪 block 時也移除它的連線與 tap
- **檢查**：`fw check --json` 由 extension host 以子行程執行，從 stdin 讀尚未存檔的內容（路徑仍需給定，用於找專案根目錄），debounce 約 300 ms。agent 不 `dlopen` 使用者的 `.so`，block 崩潰只影響該子行程。前端只在拉線當下比對型別是否相同，其他規則不重寫，以 `fw check` 為準
- **診斷**：`LoadReport` 改為結構化的 `Diagnostic { severity, code, message, line, column, blocks, ports, edges, boxes, resources }`，原有文字訊息不變；`code` 只給編輯器要個別處理的規則（R1–R6、`type_mismatch`、`stream_depth`、`call_chain`、`file_writer` 等），其餘為空。環的規則（R1、R3、R6）列出環上的連線；埠層級的問題（R2、R5、`stream_depth`、`unconnected`）列出埠（`block.port`）及接到它的連線；`call_chain` 列出兩條呼叫連線，`file_writer` 列出兩個寫入端的連線（S5）。編輯器據此標示 block 與連線，並列入 VS Code 的 Problems 面板
- **檢查沒跑成時**（S3 定案）：`fw check` 崩潰、逾時（30 s）、找不到 `fw`、輸出格式版本不符、setup script 不存在或失敗，都在畫布頂端的橫幅說明原因，並清掉先前的診斷（舊結果可能已不成立）；畫布照常顯示。setup script 出現或變更、`fw.setupScript` 改變時自動重新檢查。文字不是合法 YAML 時畫布保留上一張可解析的圖並以橫幅提示，行號由 `fw check` 放進 Problems。關閉該圖的最後一個分頁時清除其診斷
- **畫布只讀圖檔的形狀，不做第二套解析**（S3 定案）：指到檔案裡沒有的 block 的連線不畫，由 `fw check` 報告。從 Problems 點進去會開在畫布（沒有行的概念），因此編輯器標題列提供「以文字開啟」（`fw.openAsText`）；問題標在 block 與連線上，並可從畫布的問題清單定位（S5）
- **錄製的資料夾**（[子圖後續計畫](../2026-12-07-plan-subgraph-followup.md) §1.3 C 定案）：執行中，工具列顯示 box 告訴 agent 的 session 資料夾（`● <session>`），按下在檔案管理員中開啟。
- **Problems 依 target**（[子圖後續計畫](../2026-12-07-plan-subgraph-followup.md) §3 定案）：`fw check --json` 的每筆診斷帶 `targets`；Problems 與畫布只列目前 Real | Sim 的與兩者都有的，只有另一個 target 才有的在切換鈕那一側顯示 `⚠N`。`fw check` 沒有檢查目前的 target 時全部顯示。
- **子圖實例的 config 接腳與已安裝的子圖**（[子圖後續計畫](../2026-12-07-plan-subgraph-followup.md) §1.3 B 定案）：最外層的實例節點第一個接腳固定是 `config`（斜體），右鍵或雙擊為 **Create or Open Config Overrides…**：已接時開啟覆寫檔；未接時寫出 `config/<實例>.yaml`（已存在則詢問名稱），以預設檔的內容加註解列出每個讀到的檔案，並接上。詳情面板依 `fw check --json` 的 `subgraphs[].config` 列出實例讀的檔案、預設的位置與被覆寫的鍵。已安裝套件的子圖檔以唯讀的畫布開啟：上方固定說明條，編輯一律拒絕，版面不寫回套件的資料夾。
- **測試**（S3 定案）：`fw/editor` 的 `npm test` 含型別檢查、不需 VS Code 的單元測試，以及在真實 VS Code 內的整合測試（`@vscode/test-electron`，首次下載約 1 GB 到 `.vscode-test/`，對真實 `fw check`）。頁面只在 extension 的測試模式才回應探測訊息，正式版不含此路徑的行為
- **子行程的環境**：`fw check`、`fw manifest`、`fw launch` 都需要專案的建置結果（`AMENT_PREFIX_PATH`），因此 extension host 以 VS Code 視窗的環境再 source `install/setup.bash` 取得環境，快取後於該檔變更時更新（`colcon build` 後不必重開視窗）。路徑為 VS Code 設定 `fw.setupScript`，預設相對工作區的 `install/setup.bash`；專案位於較大的 workspace 內時由使用者改設定。檔案不存在時提示先 build
- **啟停（整張圖）**（S6 定案）：工具列 Run / Stop。extension host 以上述環境執行 `fw launch <圖>`（自己的 session），輸出寫到專案的 `.fw/launch/<圖>-<路徑 hash>.log`（每次 Run 清空，資料夾內有 `.gitignore`），由 Pseudoterminal 跟著檔案顯示在終端面板：不用 pipe，因為圖要活過視窗重載，pipe 關閉會影響還在寫的行程。在終端按 Ctrl-C 等同 Stop，關閉終端只關畫面、圖繼續跑；文件有未存變更時先問「存檔並啟動 / 取消」，不自動存檔。一個 extension host 共用一條 agent 連線：agent 不在就在背景啟動，斷線重連，連不上時以橫幅說明、畫布照常
  - 狀態只看 agent（依 `graph` 比對這張圖）：未執行、啟動中、執行中、停止中；`fw launch` 在框出現前結束就回到未執行，輸出留在終端
  - 停止時對 `launch_pid` 送 SIGINT（由 `fw launch` 轉送給 `ros2 launch`，沿用既有的排空與升級流程），停止中按鈕停用、不重複送訊號。`fw launch` 以環境變數 `FW_LAUNCH_PID` 傳給容器，容器於 `hello` 回報，視窗重載後可據此接回並停止，輸出也從檔案接回（`.pid` 檔與回報的值相同才接，別處啟動的 `fw launch` 沒有輸出可看）；送訊號前以 `ps` 確認該 PID 仍是 `fw launch`，不是就拒絕並說明（框可能比啟動者活得久，號碼可能已被別的行程使用）；直接以 `ros2 launch` 啟動的圖沒有此值，編輯器只顯示狀態、不提供停止
  - 執行中圖的 sha256 與編輯中的文字不同時顯示黃色提示：執行中的不是這份，重啟才生效
  - 單框啟用 / 停用沿用 Lifecycle service（§4.11），編輯器不提供按鈕；改圖後重啟整張圖
- **即時統計**（S6 定案）：有開圖的分頁才訂閱。畫布只放少量資訊：框標題顯示 lifecycle 狀態，block 顯示健康狀態，有丟資料的連線變色、游標移上去看速率與丟棄數；詳細數字放詳情面板（含 sync 埠的未配對數 `unpaired`；跳過是常態，所以不讓連線變色）。速率由前端以前後兩次的差值計算。不做歷史曲線與 log 檢視器
  - **實作規則**（S6b）：時間取 extension host 收到的時刻（頁面被擋住時計時不準）；只有一筆、換了 PID 或計數倒退（重新 configure）時速率未知，顯示 `–`。agent 斷線時數字全部收掉，不留舊值
  - 連線的數字取接收埠（`PortStats`，跨框也是）；變色的條件是自行程啟動累計 `dropped` + `discarded` + 跨框的 `lost` 大於 0，不是「此刻正在丟」：丟過一次就留著，游標移上去看目前速率與各項數字。`coalesced` 不算丟棄（§4.8）。`lost` 是整個訂閱的數字，同框多個輸入接同一輸出時各自都顯示。連到 URI 的線對到該框的 plugin 實例（`uri` 或 `uri@box`），有寫 `uri:port` 就看該埠，沒寫就加總實例的所有埠（統計分不出寫入埠與 serve 埠）；資源連線沒有佇列，沒有數字
- **tap 開關**（S6 定案）：在詳情面板的每個輸出上，只切換執行中的狀態、不改圖檔（要保留就寫進 `taps:`）；資源 tap 的 `period` 以輸入框詢問，不猜預設值。編輯器事先拿不到不可 tap 的原因，因此按下被拒後顯示原因，並停用該開關到下次啟動
  - **實作規則**（S6b）：每個輸出有 `record`、`publish` 兩個開關，只在框為 active / inactive 時顯示。被拒只停用按下的那一個（`record` 可能只是框沒有 `tap_record`，`publish` 仍可用），「下次啟動」指該框換了 PID。開關先顯示要求的值，等統計一致才改看統計；agent 沒回覆成功就回到原值。選取資源時詳情面板顯示其統計與開關；`period` 統計裡沒有，因此同一行程內記住輸入過的值，開第二個開關不再問，由圖檔 `taps:` 開啟的則要問
- **崩潰紀錄**（S6 定案）：agent 寫入 `agent_dir()/crashes.jsonl`（上限 50 筆，因為框崩潰後若沒有連線，agent 60 秒就結束，只存記憶體會遺失），訂閱回覆附上。工具列顯示這張圖的筆數與清單（框、pid、時間）。agent 只看得到斷線，沒有結束碼或原因，要看終端輸出
  - **實作規則**（S6c）：每筆 `{box, pid, graph, time}`，`time` 為 agent 看到斷線的時刻（epoch 秒）。agent 自己因超過上限而斷開的框不算崩潰（`box_down.crashed` 為 false，日誌另外說明，框可能還在跑、會再連回來）；其他沒有 `bye` 就斷線的都算，包含被 `kill -9` 或停止升級流程殺掉的框。連上 agent 之前就崩潰的框（`AgentLink` 建立之前）不會留下紀錄。上限 50 筆是全部的圖合計，最舊的先丟。讀檔時略過讀不懂的行並重寫檔案，寫不進去只記日誌，不影響 agent。檔案在 `agent_dir()`，通常重開機就消失（`XDG_RUNTIME_DIR` 或 `/tmp`）。工具列只在有紀錄時顯示 `N crashes`，清單新的在前。清單內的 Clear 清除這張圖的紀錄（`clear_crashes {graph}`，不確認、不影響其他圖），agent 改寫檔案並推送 `crashes_cleared {graph}`，開著同一張圖的其他視窗一起更新
- **未儲存的參數變更面板**（S6 定案）：在畫布工具列，依檔案與群組勾選，顯示舊值 → 新值與 `PERSIST(never)`、衝突等標記，批次 commit / discard，被拒的項目顯示原因。暫存是整個專案共用的，面板會列出其他圖的參數並註明。參數修改表單不在 M6（見 TODO），改值用 `fw params set`
  - **實作規則**（S6d）：一個群組是（檔案、片段、群組名稱），面板以 `commit` / `discard {root, units: [{file, scope, group}]}` 精確指定；原本的 `file` / `scope` / `group` 欄位以空字串表示「全部」，無法單獨指定預設群組，CLI 仍用它們、行為不變。`units` 為空時什麼都不選。同一次請求內，同一檔案的多個群組只改一次檔、在 `.fw/history/` 留一份備份
  - 暫存有變（`set`、提案、實際寫入或捨棄了內容的 commit / discard）時，agent 推送 `pending_changed {root}` 給訂閱者，`fw params` 在終端機的改動也會更新面板。編輯器收到後重新問 `diff`，最多每 250 ms 一次（演算法可能每幀提案）；另外在連上 agent、開啟分頁、打開面板、儲存 YAML 時也問一次。YAML 被編輯器以外的程式修改時 agent 不知道，衝突標記要到打開面板或 commit 被拒時才更新
  - 預設不勾選任何群組（commit 改檔，discard 改變執行中的值）；檔案列的勾選框一次切換該檔所有群組。Commit 只送 `PERSIST(never)` 以外的群組，只勾到這類群組時按鈕停用；Discard 都可送。commit / discard 都不再跳確認。被拒的群組保持勾選並顯示原因；寫回的附註（如清單改為單行、註解消失）顯示到面板關閉為止
  - 群組內有任一行衝突即標示整組（群組須一起存）；演算法提案（`applied: false`）標示於該行。「不屬於這張圖」的判斷：檔案不在這張圖的 `config://` URI 中，同時排在後面
  - 已知限制：commit 寫入的是當下暫存的最新值，每幀提案的演算法可能在畫面更新與按下按鈕之間又改了值；實際寫入的值以回覆與 `.fw/history/` 為準
- **替換 block**（S6 定案）：右鍵選單列出候選；目前有接線的埠新 block 都要有，且型別相同或為泛型，不相容的列出但不可選並附原因。只改種類那一行，名稱與其他設定不動，多出來的鍵由 `fw check` 報告
  - **實作規則**（S6e）：入口是 block 的右鍵選單「Replace block...」，清單用 VS Code 的 QuickPick（可搜尋），相容的排前面。QuickPick 沒有停用的列，因此不相容的列標上圖示與原因，按 Enter 不關閉、不做事。比對時，埠本身有具體型別就用它；泛型或 manifest 沒有這個 block 時，改用連線另一端的型別（可能有多個，都要相符）；另一端是 URI 時沒有資訊，只比埠名。呼叫埠與 serve 埠比「request -> response」，資源比資源型別；輸入側的候選含 serve 與資源埠，輸出側含呼叫埠。沒接線的埠（含 `taps:` 用到的輸出）不算，由 `fw check` 報告。種類可以跨（driver 換 algorithm），鍵名隨候選改變；還原用編輯器的 undo。M8 S6e 起樹檔也是候選、tree block 也能被換（§4.13 E2）
- **匯出**（S6 定案）：指令執行 `fw launch --no-run`，在圖旁產生 launch 檔，未存變更的處理同 Run；圖描述檔本身就是檔案，不另外匯出
  - **實作規則**（S6e）：指令 `fw: Export the launch file`，在命令面板與編輯器標題列的「…」選單。成功時以通知顯示路徑，失敗時在畫布上方的橫幅顯示原因（有多個錯誤時顯示第一個與其餘數量）。圖執行中也可匯出；`fw new` 的 `.gitignore` 忽略 `graphs/*.launch.py`，要納入版本控制須自行調整
- **block 骨架**（S6 定案）：範本放在 `fw` CLI 的子命令（與 `fw new` 同樣只有一份），既有檔案不覆蓋。入口為面板的「New block…」與 manifest 找不到的 block 的右鍵選單；右鍵時埠名取自連線、型別取自另一端，不知道的型別寫成無法編譯的 TODO，不猜
  - **實作規則**（S6e）：`fw scaffold <name> --kind algorithm|driver [--input 埠[=型別]]... [--output 埠[=型別]]... [--resource 埠[=型別]]... [--root 專案]`，檔案為 `algorithms/<name>/<name>.cpp` 或 `drivers/<name>/<name>.cpp`（`fw_add_blocks()` 自動收集，不改 CMake，重建後 manifest 輪詢會讓它出現在面板）。專案由目前資料夾往上找 `package.xml`
  - 能確定 C++ 名稱的型別只有內建 `fw/bool`、`fw/int32`、`fw/int64`、`fw/float32`、`fw/float64`、`fw/string` 與 `<pkg>/msg/<Name>`（一併 include，並以註解說明 CMake 與 `package.xml` 要補的項目，不改這兩個檔）；其他寫成 `TODO_<型別>`，沒有型別時為 `TODO_type`，`FW_REGISTER_TYPE` 的 C++ 名稱與標頭無從得知，不猜
  - 同樣不猜、寫成無法編譯的 TODO：兩個以上輸入各自的 `trigger` / `latest`（只有一個輸入時為 `trigger`）、資源的讀寫模式、沒有輸入時的 `PERIOD`。呼叫埠不產生 `CALLS` / `SERVES`，當成型別未知的一般埠，由使用者改寫
  - 拒絕且不寫檔：名稱不是 C++ 識別字、同一 block 的埠同名（框架本來就禁止）、driver 有 `params` 以外的輸入或有資源、檔案已存在。右鍵選單只在 manifest 找不到該 block 時出現；`ros` 與 `transport` 沒有自己的原始檔，按下時說明。面板的「New block…」問種類與名稱，以 `in` / `out` 兩個 TODO 型別的埠示範寫法（driver 只有 `out`），名稱已在 manifest 就拒絕（block 名稱全域唯一）；成功後在旁邊開啟檔案
  - 2026-11-30：問答由 block 編輯器取代，指令涵蓋所有子句與註冊，既有的 block 也能修改。設計與分期見 [2026-11-30-plan-block-editor.md](../2026-11-30-plan-block-editor.md)；2026-12-03 完成實作與總驗證，規則如下：
    - **CLI 單一真值（BE1–BE4、BE10）**：C++ 註冊與 struct 的讀寫全由 `fw` 執行（`fw_spec` 1.3：`fw spec schema/list/check/show/apply`、`fw scaffold --spec`），涵蓋全部 13 種 block 與 7 種非 block 型別（`params`、`hardware`、`type`、`enum`、`msg`、`service`、`file_validator`）；`fw_spec_complete` 確保框架新增子句時 spec 與編輯器同步跟進；舊旗標保留並與 `--spec` 共用同一份產生器。
    - **UI 與入口（BE6、BE11、BE14、BE15）**：符號編輯器與型別編輯器共用 WebviewPanel（嚴格 nonce CSP、純 JSX 渲染），屬性面板由 `fw spec schema --json` 動態生成並做主次版本相容檢查；側邊欄註冊 `fw.library` TreeView 列出 Blocks／Types／Parameters／Hardware。舊問答函式（`askNewBlock`、`askNewStruct`、`askNewHardware`）已刪除，所有新建入口（圖／樹 `New block…`、robot 節點 `New struct…`、`Create this block's source file`、`Write a TypeAdapter…`）與修改入口（畫布右鍵 `Edit block…`、C++／`.msg` CodeLens、庫點擊開啟）皆進入編輯器；畫布仍只放置已建置的 block。
    - **修改模式與跨檔改名（BE5、BE7–BE9）**：編輯器一律透過 `--stdin-files` 與單一原子 `WorkspaceEdit` 套用跨檔修改（UTF-8 byte 欄號換算 UTF-16、文件版本核對、單步 Undo 還原，且 `*.graph.layout.json` 先於 `*.graph.yaml` 存檔並同步重載）。修改依 BE7 分三級（自動局部改寫／列出 `todo` 並保留 method 本體／拒絕結構變更），讀不懂或外部套件以唯讀呈現；顯式改名（BE8，不猜改名）由 `fw` 解析器精確更新專案內 `*.graph.yaml`、`*.tree.yaml`、`config://` 與 `hardware:`（含隱式 `{ 新名: 舊名 }`）並以記憶體重解析驗證等價，編輯器同步更新 `*.graph.layout.json`。
    - **一件事只在一處編輯**（2026-12-24，使用者實測後定案）：左側是要建立的東西（埠、handler 表、欄位、群組、型別離開框的方式），右側只編輯左側選取的那一項；struct 的右側只有表格放不下的鍵與 fw 決定的事實。不能改的以文字呈現，不給輸入框：型別 ID 與 namespace、檔案位置、handler 的 kind 與啟動它的埠、修改模式的種類／名稱／形式。選項固定或有範圍的一律是選單，每一項附說明，超過 10 項有搜尋列；圖的 `New block…` 列出 fw 寫得出的全部種類。
    - **介面、指令、文字檔三邊都要做得到**（2027-01-02，使用者定案）：介面有的指令也要有；指令有的、要改文字檔才能改的，介面也要有。新功能一次做齊，少了哪一邊要寫明理由；介面到指令這個方向由 `editor/test/unit_commands.ts` 擋著。還缺的列在 [手把之前的框架工作](../2026-12-30-plan-sync-groups-and-exception-count.md) §5。
    - **選單的內容來自 schema**（BE6）：每個鍵與每個值在哪裡適用、收哪些型別，由 `fw spec schema` 的 `x-fw-when`、`x-fw-values`、`x-fw-types` 說明，`check_fw_spec.py` 逐條對照 `fw spec check` 的判定。唯一寫在編輯器裡的是欄位能有哪些型別（`shared/spec_fields.ts`；schema 裡欄位的型別是一段文字），整合測試把選單上的每一種都交給 fw 檢查。
    - **Handlers 表**：列是 `derived.handlers`（function 與 `operator()` 也是一列）加上 spec 自己的改動；spec 只寫改過或加入的 handler，其餘繼續由 fw 推導，所以之後加的埠與週期仍帶來自己的 handler。由埠、週期或樹帶來的（`always`）隨來源出現與消失，不能單獨移除；其他的由 `derived.can_add` 列出。檢查失敗時保留上一次的列。
    - **mcap driver 在畫布上綁定**：拖進框時問錄製檔與每個輸出的 topic（同 ROS 邊界的 topic），之後由詳情面板或右鍵選單更換。topic 清單來自 `fw rec topics <檔案>`，能不能播放與 `mcap_player` 用同一個判斷（`src/mcap_channels.hpp`）；`bags/` 以外的檔案先複製進 `bags/`，缺 `use_sim_time: true` 時一併寫入。
- **端對端測試**（S6 定案）：macOS 建置沒有 ROS 與 `fw_container`，VS Code 整合測試以真的 `fw_agent` 配假的框與假的 `fw launch`；另有 `docker/Dockerfile.editor`（`fw-dev` 加 Node、xvfb 與 VS Code 需要的函式庫）與 `docker/test_editor.sh`，跑少量真實端對端測試（真的 `fw launch`、統計、tap、`kill -9` 留下崩潰紀錄、Stop），`--all` 另跑有替身的那套
- **開發環境**：`fw new` 產生 `.devcontainer/`：薄 Dockerfile（`FROM` 基底映像）與 `devcontainer.json`，`runArgs` 預設 `--network=host --ipc=host --cap-add SYS_NICE --ulimit rtprio=99`，裝置由使用者自行加入。基底映像每個 fw 版本一份（ROS 2 + fw，arm64 / amd64）。本機沒有 fw 時，extension 以 `docker run <基底映像> fw new` 建立專案（`--user` 為本機使用者），範本只有一份
  - devcontainer 是預設而非必要：Remote-SSH 連到原生安裝的機器同樣可用，找不到 `fw` 時明確報錯。macOS 的 Docker 在 VM 內，host network 碰不到實體感測器，只用於開發與重播；接硬體時 Remote-SSH 到機器人
  - 正式部署仍為 `ros2 launch`，不依賴 VS Code
  - **實作規則**（S7）：
    - 基底映像 `fw-humble:<版本>`（`docker/Dockerfile.base`）由 `ros:humble-ros-base` 裝上 `.deb` 而成，並放入 `/usr/local/share/fw/fw-editor.vsix`。`docker/build_base.sh [arm64|amd64]` 依序產生 `.deb`、`.vsix`、映像，只建一種架構（同一台機器上兩種架構共用同一個標籤，後建的蓋過先建的）；`docker/accept_base.sh` 為驗收。entrypoint 載入 ROS 與 fw，互動 shell 由 `/etc/bash.bashrc` 載入
    - 容器內的使用者為 `fw`（uid 1000，免密碼 sudo），`devcontainer.json` 以 `remoteUser` 指定，Linux 主機上 Dev Containers 會把 uid 調成與本機相同，專案檔案不會變成 root 的
    - `fw new` 把自身版本寫進 `.devcontainer/Dockerfile` 的 `FROM`。extension 版本與 `project(fw VERSION)` 相同（單元測試與 `build_base.sh` 都檢查），`fw.baseImage` 可覆寫映像名稱
    - extension 隨映像提供：`devcontainer.json` 的 `extensions` 指向映像內的 `.vsix`，不需要 marketplace。本機視窗要用「fw: New project」時則手動安裝同一個 `.vsix`
    - 「fw: New project」問資料夾與名稱：`PATH` 上有 `fw` 就用它，否則 `docker run --user <本機使用者> <映像> fw new`，兩者都沒有時明確報錯；成功後開啟該資料夾，是否 Reopen in Container 由使用者決定
    - 專案資料夾本身就是 colcon 的工作區（在其中 `colcon build`，`fw.setupScript` 預設的 `install/setup.bash` 即在此）。開啟容器時不自動建置
    - 專案的 `.gitignore` 排除 `.fw/`（這台機器的暫存參數、歷史與執行輸出）與 `graphs/__pycache__/`。`runArgs` 不含 `SYS_PTRACE`，要用 gdb 時自行加入（`fw/docs/guides/debugging.md`）
- **分發**：M6 為本地建置的基底映像與 `.vsix`。預計供內部團隊使用，registry 與 extension 上架方式待定（§8）
