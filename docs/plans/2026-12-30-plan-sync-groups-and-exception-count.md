# 手把之前的框架工作：多組 sync、例外次數、安全寫入、圖檔設定、指令、ROS 名稱

> 狀態：2026-12-30 建立，2027-01-02 加入 §4–§6。**§6 已合併（PR #59）；§5 的指令、圖與樹的編輯已合併（#60–#62，由 #63 帶進 main）；§4 與 §5 剩下的已合併（PR #67，2027-01-03）**；**§1–§3 已做完，在 [PR #68](https://github.com/peichunhuang-1/fw/pull/68)（ABI 16），等合併**。使用者定的先後（2027-01-02）：排在 [遙控與學習類 block](2026-12-23-plan-learning-and-teleop.md) 之前。
>
> §1–§3 從 [小修計畫](2026-12-26-plan-small-fixes.md) 的 S1、S3、S33(b) 移來，都要改 ABI（descriptor 或 context 的 vtable），只能進 minor 版本；§4 是 S37 剩下的部分；§5、§6 是使用者 2027-01-02 提出的。§6 改 topic 的名稱，也適合在 minor 版本做。

## 1. 多組 sync（原 S1）

> **做完了（2027-01-03，PR #68）**。定案：class 可以有多個 `ON_SYNC`，每組寫自己的 `SYNC_EXACT` / `SYNC_SLOP`，`SYNC_TIMEOUT` 緊接在它的 `ON_SYNC` 後面；一個埠只屬於一組；函式形式與行為樹維持一組；統計分組，用 handler 的名字；`fw_spec` 升到 1.4；Block 編輯器的 sync 輸入有 **sync group** 選單。規則寫在 `framework/04-01-algorithms.md`。以下是動工前的記錄。

**現況**：一個 block 至多一組 `sync` 埠（函式與 class 形式皆然）。`fw/include/fw/descriptor.hpp` 裡 `sync_exact`、`sync_slop`、`sync_timeout` 都是整個 block 一份，不是一組一份。無法在同一 block 內宣告兩組彼此獨立的配對，例如 `(a, b)` 與 `(c, d)`。

**目標**：class 形式支援多組 `ON_SYNC`，每組有自己的 `SYNC_TIMEOUT`、`SYNC_EXACT` / `SYNC_SLOP`。

**要決定的**：

- 宣告方式：`ON_SYNC(handler, a, b)` 直接列埠（組由 handler 決定），或另有 `SYNC_GROUP(name, a, b)`。函式形式是否維持只能一組。
- 一個埠能否屬於兩組（建議不行：一則訊息只配一次）。
- 各組的佇列（sync 預設 10）、配對與丟棄的統計、health 的來源要分組。
- 牽動：descriptor（ABI）、配對器（`src/`）、manifest 與 `fw_spec`（升版本）、Block 編輯器（sync 埠要能分組）、`fw check`、docs（`algorithm-class.md`、`algorithm-function.md`，中英兩份）。
- 是否有「拆成兩個 block」做不到的實際案例；動工前先寫下一個。

## 2. `fw::Context` 查詢例外次數（原 S3）

> **做完了（2027-01-03，PR #68）**。定案：`ctx.exceptions()` 回 `{ total, recent }`，整個 block 一份；`recent` 是這個統計視窗加上前一個。以下是動工前的記錄。

**現況**：`fw::Context`（`fw/include/fw/call.hpp`）只有 `call`、`report`、`threads`、`parallel_chunks`。框架已經在數例外（`src/container_core.hpp` 每個 handler 的 `exceptions` counter，`src/container_errors.cpp` 拿它把 block 轉成 degraded，一整個統計視窗沒有例外才清掉），但 block 的程式碼拿不到，只能自己在 `try/catch` 裡數。

**目標**：block 能查自己的例外次數（總數，或最近一個統計視窗內的次數），例如據此自己降級、重置狀態或回報 error。

**要決定的**：

- 介面：`ctx.exceptions()` 回總數，或回 `{ total, window }`；是整個 block 還是指定 handler。
- `Context` 是純虛擬類別，加虛擬函式會改 vtable：只能進 minor 版本，並更新 ABI 版本號。
- 與既有行為的關係：例外已讓 block 變 degraded，`on_error` 已能處置；docs 要說清楚三者（自動 degraded、`ctx.report`、自己查次數）各在什麼時候用。
- docs：`basics.md` 的錯誤處理範例（小修計畫 §2 `basics.md` 第 6 項）做完後補上用法。
- 測試：計數與統計視窗的清除、多執行緒（`THREADS`、`FW_REENTRANT`）下的正確性。

## 3. 寫入檔案的 plugin 安全寫入（原小修計畫 S33 的 (b)）

> **做完了（2027-01-03，PR #68）**。定案：`ctx.output()` 是串流，資料結束才換上檔名，中途失敗或當掉時上一次的檔案還在；`ctx.write_file(content)` 一次換掉整個檔案。兩個都只能在 plugin 的 callback 裡用。以下是動工前的記錄。

**現況**：寫入埠的 handler 直接對 `ctx.path()` 寫；寫到一半當掉，檔案就是壞的，也沒有備份。`fw::File` 資源有 `backup_on_open`、`after_crash`，`out://` 用 `write_file`（寫完並 fsync），plugin 都沒有。小修只做了 (a)：文件說明 plugin 自己要怎麼寫。

**目標**：`PluginContext` 提供安全寫入：先寫暫存檔，eos 或 cleanup 時 fsync 再 rename 到位；或讓 plugin 套用 `fw::File` 的備份選項。

**要決定的**：

- 介面：`ctx.write_file()` 一次寫完，或 `ctx.open_output()` 回一個串流、結束時才換上。
- 執行中被讀（別的程式看著檔案）時看到的是舊檔還是寫到一半的。
- `PluginContext` 加虛擬函式會改 vtable：只能進 minor 版本，並更新 ABI 版本號。

## 4. 圖檔還只能改文字的設定（原小修計畫 S37）

**分工**：資源的 `validate` 與 `copy_on_open` 隨教學先做（教學 09 §11、T8 要用到），留在小修計畫；其餘在這裡。

**範圍**：

- 框：`priority`、`on_crash`、`stop_timeout` 等 `workers` 以外的設定；
- block：`threads`、`max_wait`、`input_timeout`、`watchdog`、`actuate`、`period`、`max_restarts`、`restart_window`，內建 block 的 `op`、`init`；
- 連線的 `link`，寫入資源的 `queue`，圖的 `cores`（`mode` 已在 PR #66 做了，`cores` 可以用同一個操作 `set_graph`），tap 的 `checkpoint`。

**做法**：放進 Details，照 UI 原則：值固定的用選單，不能改的變灰並說明原因，寫入時保留註解，和預設值相同的不寫。做完一項就從 `fw/docs/reference/limits.md`（中英）的清單拿掉。編輯邏輯已在 `fw`（§5），所以每一項是一種 `fw graph edit` 操作加上 Details 的欄位。

**先後（2027-01-02）**：使用者說 §5 的三向原則「太重要了」，這一節提前：排在小修計畫的 S38–S46 之後、§1–§3 之前（不改 ABI，不必等 minor 版本）。

**做好了（PR #67，2027-01-03 合併）**：上面的清單全部在 Details 裡，另外加上框的各種時限與統計、資源 tap 的 `period`、圖的 `ros_distro`。`fw graph edit` 現在有 47 種操作。圖檔 123 個鍵、樹檔 21 個鍵各由哪個操作寫，列在 `tests/fixtures/graph_keys.yaml` 與 `tree_keys.yaml`；不能寫的 6 個寫明理由。表漏了一個鍵，fw 的測試就失敗；畫布少了一個操作，編輯器的測試就失敗。

## 5. 介面、指令、文字檔，三邊都要做得到

**原則（使用者，2027-01-02：「這件事太重要了」）**：

1. 介面有的，指令也要有。
2. 指令有的，介面也要有。
3. 要改文字檔才能改的，介面也要有。

新功能一次做齊三邊；少了哪一邊，要在對照表寫明理由。第 1 項已完成並有測試擋著（下表）；第 2、3 項如下。

**還缺的（2027-01-02 對照指令表與三個擴充功能的原始碼，初步；動手前再逐項確認）**：

| 哪一邊 | 缺什麼 |
|---|---|
| 指令有、介面沒有 | `fw doctor`；`fw data backups` / `restore`（還原 `data://` 的備份）；`fw params set`（介面只有 diff、commit、discard）；`fw rec prune`；`fw skill --update`；`fw explain`（錯誤碼的說明與修法） |
| 要改文字、介面沒有 | §4 的清單；參數檔 `config/*.yaml` 沒有表單（欄位、單位、上下限在 `PARAMS` 裡都有，可以產生） |

**做法**：§4 之後接著做這張表；再把 `unit_commands.ts` 的測試補成雙向：`commands.md` 的每個指令都要有對應的介面，或寫明為什麼不需要（例如 `completion`、給編輯器用的 `--json`）；圖檔與樹檔的 schema 的每個鍵都要有對應的編輯操作，或寫明理由。

**做好了（PR #67，2027-01-03 合併）**：

| 缺的 | 現在 |
|---|---|
| `fw doctor`、`fw skill --update`、`fw docs` | **fw Library** 的「…」選單 |
| `fw data backups` / `restore` | 資源 Details 的 **Restore…** |
| `fw rec prune` | viewer 錄製清單的 **Remove Old Recordings…**，先列出會刪哪些 |
| `fw explain` | 畫布的問題下面的 **Why, and how to fix it** |
| `fw params set`、參數檔的表單 | `config://` 節點的 Details 就是表單：沒有東西在跑時寫檔，讀它的框在跑時送給那個框，Commit 才寫檔 |
| 終端機在沒有東西跑時改參數檔 | 新指令 `fw params edit` |

`unit_commands.ts` 已是雙向。還沒有指令的仍然只有管理 fw 版本與映像、升級專案（host）。

### 介面的每個操作都有對應的 `fw` 指令

**目標**：介面能做的事，終端機、腳本與 agent 也能做，而且結果相同。

**現況（2027-01-02 對照編輯器、viewer、host 的訊息與指令，和 `fw` 的指令表）**：

| 操作 | 指令 | 狀態 |
|---|---|---|
| 新專案、新 block / 型別、改 block、adapter、檢查、Run（含 real / sim）、匯出 launch、匯出 .deb、Library、Type Doc、參數的 diff / commit / discard、樹的 XML 匯入匯出、看 world、更新 devcontainer 的掛載 | `new`、`scaffold`、`spec`、`check`、`launch`、`pack`、`packages`、`docs`、`params`、`bt`、`sim world`、`robots migrate` | 有 |
| 錄製：清單、改名、刪除、註記、修復 | `rec` | 有 |
| Build | `fw build` | 有（#60） |
| 執行中的圖：看有哪些框在跑、**Stop**、即時統計、即時切換 tap、清除當機紀錄 | 原本沒有；畫布的 **Stop** 現在執行 `fw stop`，即時數字、tap 與當機紀錄仍直接問 `fw_agent`，指令送的是同樣的請求 | 有（#60）：`fw ps`、`stop`、`stats`、`tap`、`crashes` |
| **編輯圖檔**：加 block、連線、刪除、改名、框、group、robot、綁資源、ROS topic 與其選項、佇列、QoS、startup tap、probe、抽成子圖、config overrides… | `fw graph new`、`edit`（35 種操作）、`extract`、`operations`；TypeScript 那份已刪掉 | 有（#61） |
| **編輯樹檔**：加節點、搬移、連埠、key、型別、role… | `fw tree new`、`edit`（15 種操作）、`operations`；TypeScript 那份已刪掉 | 有（#62） |
| 管理 fw 版本與映像、升級專案（host 擴充功能） | 沒有；主機上通常沒有 `fw`，要另外決定放在哪 | 待定 |
| 畫面本身：節點位置、自動排版、開檔、顯示資料夾 | 不需要 | — |

**決定（2027-01-02）**：介面的每個操作都走 `fw`，圖檔與樹檔的編輯寫進 C++ 的 `fw`（不包裝 TypeScript）。順序是 A（§6 隱藏名稱）→ B（執行中的指令）→ C（圖的編輯）→ D（樹的編輯）→ 教學，各一個 PR。Block 編輯器早就走 `fw scaffold` 與 `fw spec apply`；這次搬的只改 YAML，不碰使用者的 C++，要防的是弄丟註解與排版。

**完成（2027-01-02）**：新舊對照圖 66,135 次、樹 15,586 次，差別都是刻意的，列在 #61、#62 的說明。指令名稱照暫定的，Build 也有 `fw build`。編輯器的每種訊息與指令在 `editor/test/unit_commands.ts` 都有對應的指令或不需要的理由，沒填就失敗。還沒有指令的只剩管理 fw 版本與映像、升級專案（host）。

**驗證**：C、D 切換前做新舊對照：每一種操作、每一個測試檔，兩邊的輸出要一字不差，才刪掉 TypeScript 那份。編輯變成非同步後，要擋住等待期間檔案又被改過的舊結果。yaml-cpp 沒有給每段文字與註解的結束位置，C 先做小試驗決定底層。

**做法**：

1. 先補執行中的部分（`fw_agent` 多半已有，成本低）：列出執行中的圖與框、停止、統計、tap、清除當機紀錄。
2. 再做圖檔與樹檔的編輯。比照 `fw spec apply`：`fw` 收一串操作、回傳改好的文字或 edits，編輯器改成呼叫它。邏輯只有一份，註解的保留沿用現有規則與測試（`yaml_spans.ts`、`unit_comments.ts` 的案例改成兩邊共用的 fixture）。
3. 加一個測試：編輯器的每種訊息與指令都要在一張表裡，寫明對應的 `fw` 指令，或寫明為什麼不需要；新按鈕沒有填就失敗。

**要決定的**：

- 指令的名稱（暫定 `fw ps`、`fw stop`、`fw stats`、`fw tap`、`fw build`、`fw graph`、`fw tree`）。
- Build 要不要有 `fw build`，或在文件與對照表寫明就是 `colcon build`。

## 6. 框架自己的 ROS topic 與 service 預設隱藏

**目標**：`ros2 topic list` 與 `ros2 service list` 只有使用者自己要的：ROS 邊界，和勾了 **publish** 的 tap。

**依據**：ROS 2 的名稱只要有一段以 `_` 開頭就是隱藏的（`rclpy` 的 `topic_or_service_is_hidden`；action 的 `/x/_action/feedback` 就是這樣）。`ros2 topic list --include-hidden-topics` 仍列得出來，知道名稱就能 `echo`。

**現況（實測：兩個框、三個 ROS 邊界 topic、一條跨框連線）**：`dev` 列出 10 個 topic、22 個 service，沒有一個是隱藏的。

| 名稱 | 來源 | 建議 |
|---|---|---|
| `/fw/<框>/<block>/<埠>`（跨框連線；`prod` 走共享記憶體時沒有） | fw | 改成 `/_fw/<框>/<block>/<埠>` |
| `/fw/<框>/flow` | fw | 改成 `/_fw/<框>/flow` |
| `/fw/tap/...` | 使用者勾了 publish | 保留。但 `_trace`、`_tree_info`、`_checkpoint`、`_key/<key>` 有一段以 `_` 開頭，**現在已經是隱藏的**，即使使用者勾了 publish：見下方待決 |
| 每個框 6 個參數 service（`get_parameters` 等） | rclcpp | 關掉（`start_parameter_services(false)`）：fw 的參數在 `config://`，不是 ROS 參數 |
| 每個框 5 個 lifecycle service 與 `transition_event` | rclcpp 的 lifecycle node | 見下方待決 |
| `/diagnostics`、`/clock`、`/tf` | ROS 的慣例名稱，其他工具靠它 | 保留 |
| `/rosout`、`/parameter_events` | ROS 2 的每個節點都有，`ros2` 指令自己也會建立 | 不動 |
| `/fw_sim/*` | 與世界的協定，fw 與 fw_sim 兩邊共用 | 改成 `/_fw_sim/*` 要兩個 repo 一起改、一起發版；排在本節最後 |

**除錯怎麼看**：`ros2 topic list --include-hidden-topics`，以及 §5 第 1 步的指令列出一張圖的跨框連線、topic 名稱與速率。

**牽動**：`src/resolve.cpp`、`src/ros/box_node.cpp`、遺失訊息的警告文字、約十個測試、docs（`boxes-ros.md`、`recording.md`、`upgrade-fw.md`，中英兩份）。一張圖的每個框要用同一版的 fw，新舊名稱混用時收不到彼此的資料。錄製檔的 channel 名稱是 `/fw/tap/...`，不變，舊的錄製照樣能播。

**完成（2027-01-02，PR #59）**：照上表。`change_state`、`get_state`、`get_available_transitions` 留著（`ros2 lifecycle` 靠這些名稱），其餘與 `transition_event` 隱藏。勾了 publish 的 trace 與 key 改成看得見的名稱（`bt/trace`、`key/<key>`），錄製檔的名稱不變。守護測試是 `tests/check_ros_names.py`。

**還沒做的**：

- `/fw_sim/*` 改名，和 fw_sim 一起發版。
- 跨框的 topic 是絕對名稱（`/_fw/<框>/<block>/<埠>`），不在機器人的 namespace 底下。同一個 ROS domain 裡有兩台機器人跑同一張圖時，兩邊的名稱會一樣。還沒試會怎樣；原本就是這樣，不是這次改的。要決定是放進 namespace、還是規定一台一個 `ROS_DOMAIN_ID` 並寫進文件。

**當時要決定的**：

- lifecycle 的 service：隱藏後 `ros2 lifecycle set / get <框>` 就不能用，因為它靠 `/<框>/get_state` 這個名稱找節點。**建議先保留 `change_state` 與 `get_state`**，等 §5 有 `fw` 指令可以暫停、恢復一個框再決定；其餘三個與 `transition_event` 隱藏。能不能以 remap 做到、`ros2 lifecycle` 是否仍可用，動工時先驗證。
- 勾了 publish 的 trace 與 key 要不要改成看得見（改名會影響 viewer 與錄製檔的名稱；建議只改發布的 topic，錄製的 channel 不動）。
- 守護測試：跑一張圖，`ros2 topic list` 與 `service list` 的結果必須剛好等於邊界、publish 的 tap 與上表保留的名稱。
