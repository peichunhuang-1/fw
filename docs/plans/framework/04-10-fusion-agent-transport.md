# §4.10–§4.12 融合、除錯控制介面、transport

> fw 框架計畫 · [目錄](README.md)

## 4.10 融合

### A. 執行期融合（預設）

- `fw_container` 載入各 `.so`，從 registry 取得描述子，依圖描述檔中該行程框的子圖，在記憶體內直接串接
- 框內連線直接傳遞 `shared_ptr<const T>`；trigger、latest、sync、Gate 等語意由框架排程器實作
- 只有跨框連線建立 ROS 2 pub/sub（`link: shm` 的連線改為共享記憶體 ring，§4.3「同機快速連線」）
- 每個行程框為一個 LifecycleNode，框內 block 經描述子取得 configure / activate 等回呼
- 保留「改圖不需重新編譯」；每條邊的成本為一次間接呼叫

### B. 編譯期融合（選用；未實作）

> 現況：M7 只做了量測（§6），結論是目前不值得做；`fw freeze` 列在 §8。以下是當初的設計方向。

- `fw freeze graph.yaml --box=<name>`：將行程框子圖產生為單一 `.cc`，以框架模板串成直接呼叫，讓編譯器 inline
- 適用 kHz 等級控制迴圈；代價為該框改圖需重新編譯
- 需演算法以原始碼或 header 提供才能 inline；僅有 `.so` 時效益接近 A

### 可觀測性

框內連線不是 ROS topic，`ros2 topic echo` 看不到。框架提供 **tap**：可選擇將內部資料同步發佈至 ROS 2 或錄製至 mcap，只在開啟時序列化。
- **tap 的對象是輸出埠**（`block.port`）而不是連線：同一輸出接到多個輸入時資料相同，不重複錄製。driver、ROS 輸入的輸出也可 tap；跨框連線在來源框 tap；未接任何連線的輸出也可 tap
- **設定**：圖上的 `taps`（`{ output, record, publish }`）為初始狀態，不可 tap 時為載入錯誤；執行中以 `Container::set_tap(output, {record, publish})` 切換（M6 的控制通道使用它），不可 tap 時拒絕並回傳原因，與載入檢查同一套
- 可 tap 的輸出：型別具 `.msg` 形式（錄完整內容），或行程內型別宣告了檢視（錄檢視內容，§4.5）。`fw::Shared<T>` 是資源、不經輸出埠流動，以下方的資源 tap 觀測
- 不可 tap 時一律說明原因與改法：圖描述檔的 `taps` 於載入時報錯、控制通道的 tap 請求被拒並回傳原因、編輯器停用該輸出的 tap 開關並以相同訊息提示，例如 `output 'map.atlas' carries the in-process type 'slam/Atlas' (no .msg form); to tap it, declare a view: FW_REGISTER_TYPE(slam::Atlas, "slam/Atlas", VIEW(SomeMsg, &to_msg))`；另有「該 block 不含 ROS 編譯」「輸出不存在」「設了 `record` 但行程框沒有 `tap_record`」
- **名稱**：發佈的 topic 與錄製的 channel 皆為 `/fw/tap/<box>/<block>/<port>`（不用跨框的 `/fw/<box>/<block>/<port>`：同名掛兩種型別，DDS 會衝突），重播時名稱一致
- **執行緒與佇列**：worker 在送出輸出時（block 仍占用，順序即執行順序）只檢查旗標並把訊息指標放入行程框的 tap 佇列（**無鎖**有界佇列，configure 時配好 `tap_queue` 格：送出端以原子操作取得一格寫入，不等待任何執行緒，tap 執行緒被中斷或優先權較低都不會擋住 worker，即時行程框因此沒有優先權反轉；只有佇列真的滿了才丟棄並計數。送出端取得一格後被中斷時，tap 執行緒等它寫完才往下處理，延後的只是錄製）；每框一條 tap 執行緒做檢視轉換、序列化（錄製與發佈共用一份）、寫 mcap、publish。tap 不反壓資料流
    - 2026-11-17 補定（與對照實作比較 CPU 時發現）：tap 執行緒原本每 5 ms 醒來檢查佇列，補償送出端不取鎖的通知可能漏接，框裡沒有任何 tap 也一樣（每框約 0.3% 的單核）。改為以號誌喚醒：tap 執行緒要睡之前先設「睡眠中」旗標、再看一次佇列，送出端放入後看到旗標才 post（`sem_post` / `dispatch_semaphore_signal`，不取鎖、不阻塞，兩邊以 seq_cst 原子操作確保不漏接）。tap 執行緒只在有錄製時每 100 ms 醒來一次（`tap_tick`），其餘時間只由送出與停止喚醒。2026-11-17 再補：原本 `tap_tick` 在框存在期間一直每 100 ms 呼叫（沒有錄製也是），改為收到 tap 的訊息後才開始、`tap_tick` 回報錄製檔已沒有待寫的內容（chunk 已收尾、緩衝已寫出）就停，下一筆 tap 的訊息再開始
  - 佇列上限 `tap_queue`（行程框設定，預設 256 筆；存的是指標，但會占住影像等大物件），滿了丟棄並計入 `tap_dropped`、警示一次
  - tap 佇列中的項目屬於「未完成的工作」：計入閒置判定（§4.3），`lossless` driver 等錄完才送下一筆，job 模式等錄完才結束。tap 執行緒不依賴框內資料、每項必定結束（錄完或失敗計數後移除），不會讓 driver 永遠等待，也不在任何環上
  - deactivate：框內排空（只看靜止）完成後，在剩餘的 `stop_timeout` 內等 tap 佇列清空，等不完則丟棄並計數、警示，照常完成；tap 不會造成 `restart_required`。tap 丟棄的是觀測紀錄，不算已進框的資料（§5）
  - 文件說明：tap 佇列持有訊息參照，tap 開啟時取值參數的下游不再是唯一持有者，大型資料可能由移交改為複製（§4.2）；tap 統計標示此影響
- 檢視轉換只在 tap 開啟時執行，於 tap 的背景執行緒進行（框內資料不可變，交出不需複製），不延後排程；轉換拋出的例外計入 tap 統計並記錄，不影響資料流
- **mcap 錄製**：
  - 行程框設定 `tap_record: true` / `false`（M9 S1 起；M4 S6 的 `out://` URI 寫法為載入錯誤，訊息指出改法）：錄製檔固定為 `out/runs/<session>/<box>-<run>.mcap`（session、檔名規則見 §6 M9 R1、R2、S1-9、S1-10；放其他磁碟以 symlink）；寫到 `.partial`，關檔時改名；每次 configure 後第一筆錄製時建檔，建檔時寫入 metadata `fw_run` 與 attachment（圖檔、樹檔、manifest 片段，S1-11），cleanup 時關閉並寫入索引；沒有錄製就不建檔。session 不可用（`FW_SESSION` 的資料夾不存在）時報錯、不錄製，publish 照常。錄製本身維持 tap 執行緒的實作；plugin 路徑可用 `{session}`
  - zstd chunk 壓縮；行程異常結束時已寫入的 chunk 可用 `mcap recover` 救回
    - 2026-12-23 起由 fw 自己的 `McapFile`（`fw/src/ros/mcap_file.hpp`）寫檔，錄製與 `out://x.mcap` 共用；記錄的格式仍用 mcap 函式庫的函式，內容與它的 `McapWriter` 逐位元組相同（`tests/test_mcap_file.cpp`）。原因有二。**磁碟滿**：`McapWriter` 寫失敗後保留整個 chunk，之後每筆訊息都接在後面再試一次，記憶體沒有上限（實測 96 筆 1 MB 寫失敗後多 259 MB）；現在一個 chunk 要嘛整個在檔案裡，要嘛整個丟掉並把檔案退回原處，空間騰出後接著寫。**CPU**：1080p 影像 30 Hz 的錄製從每秒 198 ms 降到 50 ms：校驗碼改用 CPU 的指令（原本查表，一張 1.6 ms），先壓縮四小段樣本，縮小不到兩成就不壓縮（相機影像多是雜訊，zstd 處理完整張才知道沒有用），也不先複製到 chunk 的緩衝區。取捨：縮小不到兩成的大訊息不再壓縮，檔案最多大四分之一
    - 2026-11-13 補定（長測發現：跑 30 秒後 SIGKILL，低流量的框救回 0 筆）：chunk 的收尾條件是「寫滿 768 KB」或「開啟超過 1 秒」先到者為準。流量大的框先寫滿，檔案與原本相同；流量小的框每秒收尾一次，異常結束最多丟最後約 1 秒。由 tap 執行緒約每 100 ms 檢查（`Container::Options::tap_tick` → `TapRecorder::flush_older`）；錄製檔改由自己的 sink 直接寫 `.partial` 的 fd（mcap 內建的檔案 sink 無法要求 flush）。只做到寫入核心（行程崩潰不丟），沒有 fsync（整機斷電仍可能丟）。1 秒目前是常數 `kRecordingChunkAge`，是否開放成圖檔的鍵待定
  - schema 為 `ros2msg`：由 ament index 讀 `share/<pkg>/msg/*.msg`，遞迴展開依賴型別（與 rosbag2 相同的 `MSG: pkg/Type` 格式）；找不到定義時照常錄製並警示一次（Foxglove 無法解碼）
  - `log_time` 為寫入當下的 ROS 時鐘、`publish_time` 為信封時間戳記（為負時寫 0 並計入 `stamp_invalid`），`sequence` 每個 channel 遞增；channel metadata 標示 `fw_tap=1`、`fw_box`、`fw_block`、`fw_port`、`fw_type`（埠型別），檢視另標 `fw_view=1`（重播時據此以 `publish_time` 為信封時間戳記，並拒絕把檢視當原型別重播，§4.7）；訊息內容（含 `header`）原樣錄製，不覆寫
  - 多個行程框各自一個檔案，重播時以 `file: [a.mcap, b.mcap]` 合併（§4.7）；執行中新開的 tap 在已開啟的檔案新增 channel
- **發佈至 ROS 2**：原型別（或檢視型別）、內容原樣，QoS reliable / volatile / depth 10（`ros2 topic echo`、RViz 預設以 reliable 訂閱，best_effort 的 publisher 會不相容），於 tap 執行緒 publish，供觀察
- **統計**：每個 tap 的 `queued`、`recorded`、`published`、`dropped`、`failed`、`bytes`；行程框的 mcap 路徑與大小
- **資源 tap**（M4 S9 定案，T1–T8）：
  - **圖上的寫法**（T1）：`taps: [{ resource: atlas, period: 1s, record: true, publish: false }]`；`period` 必填（框架不猜），`output` 與 `resource` 只能擇一，`period` 只用於 `resource`。topic 與 channel 為 `/fw/tap/<box>/<資源>`（資源與 block 共用名稱空間，不會撞名），channel metadata 另標 `fw_resource`
  - **可 tap 的條件**（T2）：同輸出 tap，資源型別需有 `.msg` 形式或宣告 `VIEW`，否則載入錯誤並附宣告 `VIEW` 的寫法；`fw::File` 不可 tap
  - **取值**（T3）：在 tap 執行緒進行。`versioned` 固定最新發布版本，不擋任何人；`writer_pref` 經 FIFO 等待名單取讀鎖（與一般讀取者同樣排隊，計入資源的讀取與持有統計），COW 型別於鎖內 O(1) 複製後立即放鎖、在鎖外轉換，非 COW 型別在轉換與序列化期間持有讀鎖、會擋住寫入者（文件說明）；tap 持有讀鎖期間算未完成的工作（等它的 block 不會讓行程框被判定為靜止）
  - **時鐘**（T4）：依行程框的 ROS 時鐘（同 PERIOD，重播時跟著模擬時間），錯過的取樣直接跳過，時鐘倒退時重新起算；排程從 activate（或 `set_resource_tap`）當下起算，第一筆在一個 `period` 之後，還沒收到第一筆 `/clock` 時從收到後起算
  - **沒變就不取樣**（T5）：以資源的變更計數判斷，自上次取樣後沒有寫入（含生命週期回呼的寫入）即跳過，計入 `unchanged`
  - **時間戳記**（T6）：`publish_time` 為產生該版本的寫入的觸發時間戳記（同 `.version` 埠；生命週期回呼的寫入沒有觸發時間，為 0）；`log_time` 為寫入 tap 檔的當下
  - **結束時取樣**（T7）：資源結束（所有寫入者結束）時，若自上次取樣後有變更，補取一次，因此 job 模式錄到最終狀態；這一筆計入 tap 佇列（閒置判定）
  - **執行期開關**（T8）：`Container::set_tap` 也接受資源名稱與 `period`（`set_resource_tap(resource, record, publish, period)`）；只在 active 期間定期取樣；統計沿用 tap 統計，另加 `sampled`、`unchanged`

## 4.11 除錯控制介面與 fw_agent

控制分為兩種使用者，走不同通道：

| 使用者 | 操作 | 通道 |
|---|---|---|
| 工程師除錯（編輯器、CLI） | 執行統計、開關輸出的 tap、暫存參數 diff / commit、健康狀態 | unix socket（經 `fw_agent`；編輯器由 extension host 連線，§4.9） |
| 機器人上的其他程式 | 執行期啟用 / 停用行程框 | ROS 2 Lifecycle 標準 service（行程框本身即 LifecycleNode，不另做自訂 service） |

- 執行期由程式修改參數時，走 filesystem plugin 的「參數提案」輸入埠（§4.8），同樣進入暫存層
- 其他程式要對圖內演算法下指令（結束建圖、全域定位等），經 `ros_service_in` 呼叫圖內 `SERVES` 的 block（§4.3、§4.7），屬資料流的一部分，不是控制介面
- **`fw_agent`**：每台機器一個常駐程式；以 unix socket 與本機各 `fw_container`、CLI、編輯器溝通；負責參數 YAML、`.fw/pending/`、`.fw/history/`（為唯一寫入者；圖描述檔由 VS Code 或手動編輯，資料檔由容器內的 plugin 寫入，見 §4.8）、崩潰紀錄，以及在編輯器與容器之間轉發統計與 tap 開關；不開啟行程（啟停見 §4.9，重啟見 §5）。目前只支援單機
- **agent 的輸出不阻塞**（M6 定案）：agent 只有一條執行緒，每個客戶端有獨立的發送緩衝；未送出的資料超過 1 MiB 時略過統計（下一秒有新的），超過 16 MiB 即斷線，慢的客戶端不影響其他連線。等待容器回覆 `checked` 也不阻塞迴圈
  - 2026-11-16 補定（程式碼審視 B4）：二進位 frame 的長度欄位要檢查。長度小於 12（frame 的固定欄位）或內容超過 16 MiB（`kStreamBudget`，框端每個 channel 的預算，不會有更大的 frame）時，`take_message` 把訊息標為 `broken`，`fw_agent` 關閉該連線；viewer 的 `FrameParser.push` 同樣以 16 MiB 為上限，超過時回傳 `false`，`AgentStream` 關閉 socket 後照一般斷線處理。在此之前，一個壞的長度會讓接收端一直等資料並無限累積緩衝
  - 2026-11-16 補定（程式碼審視，最先修正的幾項）：框端 `AgentLink` 的連線執行緒把一則訊息的整個處理包在 `try` 內（yaml-cpp 與 `std::sto*` 只能丟例外），格式不對的訊息只記到 stderr 並略過；先前例外會穿出執行緒，讓整個行程框結束。`propose()` 送出期間持有連線的 `shared_ptr`，重連不會讓它寫到已關閉的 fd。editor 的 `AgentClient.close()` 會讓還在等回覆的請求以錯誤結束，不再懸著
- **統計推送**（M6 定案）：容器只在有編輯器訂閱時才每秒推送；`hello` 帶 pid、圖檔路徑、圖的 sha256、`FW_LAUNCH_PID`，agent 重啟後依容器重新連線的 `hello` 重建狀態。tap 開關轉給 `set_tap` / `set_resource_tap`，被拒時原樣傳回原因
  - **協定**（M6 S2 定案）：編輯器送 `subscribe`（回覆帶目前的框：`box`、`pid`、`graph`、`sha256`、`launch_pid`）/ `unsubscribe`、`tap {pid, output | resource, record, publish, period_s}`；框以 pid 指定（不同專案的框可能同名）。訂閱者另收到推送 `stats {box, pid, state, stats}`、`box_up {info}`、`box_down {box, pid, crashed, crash}`（`crash` 只在崩潰時附上，內容同崩潰紀錄）、`crashes_cleared {graph}`、`pending_changed {root}`（S6d）；訂閱回覆另帶 `crashes`（最舊的在前）；推送有 `op`、回覆沒有，回覆仍依請求順序。`stats` 含 `BoxStats` 全部欄位（健康狀態在內，時間以 ns 為單位、欄位名加 `_ns`），`state` 為 lifecycle 狀態；agent 不解析、原樣轉發。訂閱不分專案，由 extension 依 `graph` 篩選
- **`fw_agent` 的啟動與存活**（M4 S3 定案）：
  - 不放進 launch 檔：每台機器只有一個，若是某個 launch 的子行程，該 launch 停止時會連帶停掉其他專案正在用的 agent
  - **誰需要誰確保**：每個 `fw_container` 在 configure 時確保 agent 在跑（不存在就在背景啟動，保持連線）；`fw params`、編輯器亦同。崩潰記錄（S8）必須事先在場，因此不能只在有請求時才啟動。agent 掛掉時容器偵測到斷線即重新啟動並重連；單一實例以鎖檔保證；socket 為 `$XDG_RUNTIME_DIR/fw/agent.sock`，只有本人可讀寫
  - 容器不依賴 agent 也能執行（重新啟動只讀 YAML），agent 只負責線上修改、存檔與崩潰記錄（重啟由 `fw_container` 外層執行，§5）
  - **結束條件**：沒有任何連線、而且手上沒有待辦（進行中的檔案寫入），兩者同時成立持續 60 秒才結束；倒數中有人連線或出現新待辦即取消，條件再次成立時重新計時。結束時先關閉監聽 socket、釋放鎖檔再退出，此時來連線的一方連不上，自行啟動新的 agent
    - 2026-11-13 補定（review P10）：判定到期後、真的離開前，再以不等待的 `poll` 看一次監聽 socket；有連線在等（在最後一次 `poll` 之後連進來、還在 backlog 裡）就接下來並取消離開，否則關閉 socket 時它會被丟掉，客戶端看到的是「連上了，卻讀到 EOF」，也不會去啟動新的 agent。這只把空窗從最多 1 秒縮到幾微秒，所以一次性的客戶端還要自己補一次：`fw` 的 agent 請求（`fw params`、`fw data`）在讀到第一個回覆前連線被關掉時，重新連線（必要時啟動新的 agent）再送一次，只重試一次；連線還開著但沒有回覆（逾時）不重試。框的 `AgentLink` 本來就會重連。editor、viewer 沒有改（它們長時間連著，打開時剛好撞上的機率很低）
  - **崩潰的判斷不靠時間**：正常結束前容器先告知 agent，沒告知就斷線即崩潰（作業系統在行程結束時關閉其 socket），agent 立即處理；卡住而未崩潰屬 watchdog（§8）
  - 協定：unix socket 上一行一個 JSON 訊息（解析用 yaml-cpp）。容器連上後回報持有的 URI（路徑、片段、參數型別），agent 把暫存層的變動推給持有該 URI 的容器；多個客戶端時後寫覆蓋，每次變動推給所有連線中的客戶端
  - 每個框只疊上它連線期間被 set 的暫存（框連上時回報已套用的值，agent 依此記錄、重啟後亦可重建）：後來才啟動的框不因別人 commit / discard 而套用它啟動時沒有的暫存，與「啟動只讀 YAML」一致
  - agent 啟動後先關閉繼承來的所有檔案描述子（3 以上）：它由忙碌行程（如 `fw_container`）的執行緒啟動且長期存在，繼承到的 pipe / socket 會讓另一端一直等不到結束
  - **與 `ros2 launch` 的分工**（M4 S8 定案）：行程的重啟不由 agent 執行，而由 `fw_container` 外層（§5「行程框監看」）執行：外層是 launch 的子行程，內層崩潰時 launch 看到的行程不變，Ctrl-C / SIGTERM 照常經外層轉送。agent 只觀察：內層斷線且未道別即記錄為崩潰（供 `fw status` / 編輯器查詢）；外層與重啟不依賴 agent
- **權限**（M6 定案）：沒有網路連接埠，只有本人可讀寫的 unix socket；不需要 token。遠端經 VS Code Remote
- **圖一致性**：容器回報執行中的圖描述檔 hash，與編輯器開啟的版本不同時提示
- **不支援執行中改圖**：新增、移除 block 或改連線需重啟該行程框；參數可熱更新
- **不影響即時性**：控制請求在容器內獨立的低優先執行緒處理；統計在有編輯器訂閱時每秒推送一次
- **多客戶端**：同時修改同一參數時後寫覆蓋，並通知其他已連線的客戶端

## 4.12 transport

> 現況：只有 ROS 2 的對外送出（M2 完成）。gRPC / WebSocket adapter 與自訂 IDL 產生器未實作，列在 §8。

- 每個外部協定一個 adapter（ROS 2 msg、gRPC/protobuf、WebSocket/JSON），方向為對外送出；接收既有 ROS topic 見 §4.7 的 ROS 輸入模板
- ROS 2 對外送出：`FW_REGISTER_ROS_OUTPUT(name, INPUTS(("odom", Odometry, trigger)))`（埠照一般輸入埠寫出 `trigger`），topic、`stamp`、QoS 逐埠在圖上設定（同 ROS 輸入；durability 可設 transient_local，如 `/map`）。送出路徑同跨框：在遞送該訊息的執行緒上序列化並 publish（上游處理函式返回後的 worker，或跨框 / ROS 接收的執行緒），本身沒有佇列，埠上設定佇列或 `MAX_WAIT` 為載入錯誤
- `stamp: envelope`（§4.3「時間戳記」）不修改共享的不可變資料，依型別：
  - TypeAdapter 型別（`fw::Image`）：本來就要轉成 ROS 型別，直接寫在轉出的物件上，無額外成本
  - `header` 位置固定的 `.msg`（`header` 之前的最上層欄位皆為固定大小，由 rosidl introspection 判斷；`header` 是第一個欄位時必然成立，`sensor_msgs` / `geometry_msgs` / `nav_msgs` 皆是）：第一次送出時以該訊息的複本分別寫入兩個不同的特殊 stamp 並序列化，比對兩者找出 stamp 所在的 8 bytes 與 byte 順序（不假設 RMW 的編碼方式），之後每筆序列化後直接覆寫這 8 bytes。兩份結果長度不同、或差異不是正好一段連續的 8 bytes 時判定探測失敗
  - 其他（含探測失敗）：每筆複製一份、寫入 stamp 後再序列化
  - 信封時間戳記為負或超出 `int32` 秒數時該筆計入 failed
- 前期以 `.msg` 為來源；後期以 IDL 自動產生欄位一致的對外轉換程式（§4.5）
- 僅語意不同的映射（座標系、單位換算）需手寫
- 在圖上為最外圈的特殊 block
- **TF 輸出**：`FW_REGISTER_TF_OUTPUT(name, INPUTS(("odom", TransformStamped, trigger), ...))`，固定埠，Nav2 等以 TF 取得位姿的下游直接使用
  - 型別為 `geometry_msgs/TransformStamped`（本身帶 parent / child frame，可跨框），也接受 `tf2_msgs/TFMessage`
  - static 標在**埠**上（圖上逐埠 `static`）而不是連線上：每個輸入埠只有一條上游，兩者等價，連線因此不必帶只有 `tf_out` 用到的屬性
  - TransformStamped 預設 `stamp: envelope`；TFMessage 沒有頂層 header，只能 `message`
  - `/tf_static`：保留每個 child frame 最新的 static transform，每次重送完整集合（transient_local、depth 1，同 tf2_ros 的 StaticTransformBroadcaster），否則晚加入的訂閱者只收到最後一筆
  - `/tf`：reliable、depth 100（tf2 預設）；同一框內所有 `tf_out` 共用一個 `/tf` publisher
