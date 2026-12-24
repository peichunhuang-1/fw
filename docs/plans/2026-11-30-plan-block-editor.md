# Block 編輯器：取代 New block 的問答

> 狀態：第一階段（1.1–1.9）、2a.1–2a.5、2b.1–2b.6 與第三階段總驗證皆已於 2026-12-03 完成（`2a.6` 教學文件與截圖重做依使用者決定保留給使用者自行重寫）；2026-12-24 依使用者實測再修正（§6 最後一筆）。決定見 §1，使用者已逐點同意，包含一次矛盾檢查後的修正。
>
> 本計畫照 device 計畫的慣例：
> - 設計規則（§2）在實作期間以本計畫為準；
> - 實作後寫回框架計畫 §4.9（[04-09-editor.md](framework/04-09-editor.md)）；
> - 實作的紀錄記入 §6。
>
> 推翻的既有定案：
> - 附錄 F（[appendix-f-ui-improvement.md](framework/appendix-f-ui-improvement.md)）§6 的 A7：New block 不表達 timer、service、佇列、`ON_CONFIGURE`；
> - 附錄 F §6 的 A8：不對既有的 block 加埠；
> - 附錄 F §1.1：「`FW_COW_TYPE` 與 `fw_save` / `fw_load` 不產生」。
>
> 附錄 F §4.2 列的「還要從空檔開始手寫的」，全部列入第一階段。

## 0. 目標

- New block 的問答已經不適合，因為種類越來越多。這些問答是 `editor/src/new_block.ts` 的 `askNewBlock`、`askNewStruct`、`askNewHardware`。
- 改成 **block 編輯器**：外觀像 KiCad 的 symbol editor，左右兩側是輸入與輸出，可以 +/-，每個 pin 有自己的屬性。
- 埠的型別是新型別時，進入**型別編輯器**，由它產生 params、type、hardware 等。
- 編輯器完全取代問答，也能**修改既有的 block**。
- 指令先要完整：註冊巨集的每個子句與選項、每種註冊，都要能由 `fw` 產生。編輯器建構在指令之上。
- 不在範圍內：
  - 圖檔的選填項目，仍在文字模式處理（附錄 F §4.2 末段）：框的 `workers`、`tap_record`、`on_crash`；資源的 `policy`、`store`；圖的 `cores`、`taps:`。
  - robot.yaml：它屬於機器人的 repo。

## 1. 決定（2026-11-30）

**Q1 可以修改既有的 block。** 分成 2a（新建）與 2b（修改）兩段。推翻附錄 F §6 的 A8。

**Q2 涵蓋所有子句與選項。**
- 推翻 A7：佇列、service、生命週期等成為 pin 或 block 的屬性。
- 附錄 F §4.2 的整種註冊一併列入：ROS 邊界、專案自己的 `.msg`、mcap driver、fs plugin、`FW_ENUM`、`FW_TILE_TYPE`、file validator、有容器欄位的型別。
- 推翻 §1.1：`FW_COW_TYPE`、`fw_save` / `fw_load` 也產生。

**Q3 `fw` 讀寫 JSON 規格（spec）。** 以下是矛盾檢查後的形式：
- spec 是 fw 以使用者的概念定義的模型，不是 manifest 的形狀。
- 只有和 manifest 意義相同的欄位才和它同名。
- 建置後 manifest 應有的樣子，由 fw 的對映算出（BE3）。
- 時間一律用 ns；數值是字面值或 `{cpp}`；型別是 `{id?, cpp?}`。

**Q4 介面的位置。**
- 符號編輯器開在 WebviewPanel 分頁。
- 側邊欄放原生的 TreeView 當作「庫」，列出專案的 block、type、params、hardware。

**Q5 唯讀的 `fw spec show` 放在第一階段。** 它從原始碼讀出 spec；寫回（`fw spec apply`）留在 2b。

**Q6 2b 的修改分三級（BE7）**，而且永遠不刪 method 的本體。

**Q7 改埠名時，fw 連同圖檔與樹檔裡的參照一起改（BE8）。** 使用者 2026-11-30 確認。

**Q8 型別編輯器改欄位名時，也照同一套方法更新參照（BE8）。** 使用者 2026-11-30 同意。

### 2a / 2b 設計決定（2026-12-01 使用者確認）

- **D1（2a.1）**：`fw_spec` 升 `1.3` 新增 `kind: "service"`（鍵 `name`、`namespace`、`file`、`request`、`response`，產生 `types/<snake>.hpp` 含 `struct Request` / `struct Response` 與兩筆 `FW_REGISTER_TYPE`；`fw spec show`/`list` 讀回為單一 `service`）；`fw types --json` 補列尚未建置的 `msg/*.msg`，並新增 `"services": [...]`（ROS `.srv` 與專案服務 struct）。
- **D2（2a.1 / 2b.1）**：2a.1 為 `fw spec check --json` 補上 `--stdin-files` 與 `derived.files` 檔案預覽、`fw scaffold --spec` 補上 `--json`、`fw types` 補上 `--stdin-files`；2b.1 為 `fw spec check` 新增 `--edit <檔案>[#<名稱>]` 並回報 BE7 `level`。
- **D3（2a.2 / 2a.3）**：側邊欄註冊 `fw.library` TreeView，頂層四組 **Blocks**、**Types**、**Parameters**、**Hardware**，各附行內 `+`；符號編輯器與型別編輯器共用同一個 Webview bundle（`dist/spec_editor.js`），從 pin 點「New type…」在同一面板內推入子視圖並建好回填。
- **D4（2a.5 / 2a.6）**：新型別 `wire` + `adapter: true` 直接於型別編輯器建立；畫布對既有型別的 `Write a TypeAdapter…` 在 2a 保留既有行為並納入 e2e，2b.3 改走 `fw spec apply` 的 `WorkspaceEdit`；2a.5 e2e 通過後刪除 `askNewBlock`、`askNewStruct`、`askNewHardware`；2a.6 重寫 18 頁範例教學，原先因問答限制而手寫的註冊全部改由新編輯器建立。
- **D5（2b.1 / 2b.4）**：不猜改名，編輯器明確送 `renames`（CLI `--rename <舊>=<新>`）；`edits` 以 1-based `{line, col}`（UTF-8 byte 欄號，extension 以 `Buffer` 換算 UTF-16 `Position`）傳遞，測試固定覆蓋中文註解。

## 2. 規則

**BE1 C++ 只由 fw 讀寫。**
- 編輯器不解讀、也不產生 C++。
- 它只和 fw 交換 spec，畫出 fw 回傳的結果，並原樣套用 fw 算出的修改。
- 顯示 fw 產生的文字（預覽、diff）不算解讀。

**BE2 spec 的形式。**
- **名稱與版本**：名稱 `fw_spec`，版本寫成「主.次」，從 `1.0` 起。新增選填欄位升次版本；改名、改意義、刪欄位升主版本。
- **範圍**：一份 spec 描述一個註冊或一個 struct：
  - block（各種 kind）；
  - params、hardware；
  - type，含 `VIEW`、TypeAdapter、`FW_COW_TYPE`、`FW_TILE_TYPE`、`fw_save` / `fw_load`；
  - enum、`.msg`、file validator。
- **用使用者的概念**：
  - 輸入的角色：trigger、latest、sync、inout；
  - 寫 device 的輸出；
  - 寫成 function 還是 class；
  - 每個 handler 用到（USES）與送出（EMITS）哪些埠。
- **值的寫法**：
  - 時間是 ns 整數。
  - 數值欄位是字面值，或 `{"cpp": "<原文>"}`。後者用在讀原始碼時遇到常數、運算式或 `INIT` 的值。
  - 型別是 `{"id": ..., "cpp": ...}`，兩者至少要有一個。讀原始碼時，只有能從檔案裡的 `using` 把別名解析成 ID，才會有 `id`。例如 Ekf 的 `using geometry_msgs::msg::PoseWithCovarianceStamped;`。
- **不收的欄位**：只出現在 manifest 的輸出欄位：`wire`、`stamped`、`view`、`cow`、`store`、`generic`、`source`。
- **嚴格**：不認得的 key 一律是錯誤，訊息寫出 key 的名字。

**BE3 對映與標準答案。** fw 提供 `manifest_view(spec)`：算出建置後 manifest 裡這個 block 應有的內容，例如「寫 device 的輸出」對映到 `safe_stop` handler 的 `emits`。標準答案有四條：

1. 產生 → 建置 → manifest，要等於 `manifest_view(spec)`。`{cpp}` 的值不比對。
2. `fw spec show` 讀回產生的檔案，要等於原 spec。
3. 專案裡每一個註冊，`fw spec show` 讀原始碼的結果都要和建置後的 manifest 一致（只比能解析出的部分）。
4. （2b）對每一個註冊套用「沒有變動」的 spec，檔案要逐位元組不變。

manifest 沒有的欄位（`INIT` 的原文、function / class）靠第 2 條驗證。不為了 spec 去改 descriptor：一改就要升 ABI，每個專案都得重建。

**BE4 指令。** 指令名稱 2026-11-30 和 schema 一起確認。

| 指令 | 作用 |
|---|---|
| `fw spec schema [--json]` | spec 的 schema：版本、欄位、各 kind 可用的子句與選項。屬性面板照它生成 |
| `fw spec list [--json]` | 專案原始碼裡的每個註冊與 struct：檔案、行、kind、名稱、是否已建置 |
| `fw spec check --json [--stdin-files]` | 只檢查、不寫檔。回傳問題（指到 spec 的路徑）與推導後的 spec：是否被迫成為 class、哪些輸出寫 device、handler 矩陣哪些格可用 |
| `fw spec show <檔案>[#<名稱>] [--json] [--stdin-files]` | 從原始碼讀出 spec；讀不懂時說明原因 |
| `fw scaffold --spec <檔案或 ->` | 依 spec 建立新檔 |
| `fw spec apply ...`（2b） | 依 spec 修改既有的檔案 |

現有的 `fw scaffold <Name> --kind ... --input ...` 保留：旗標先轉成 spec 再產生。產生程式碼的程式只有一份。

**BE5 修改的傳遞方式。**
- 編輯器呼叫 fw 時，一律用 `--stdin-files` 送上未存檔的內容，做法同 `fw check`。
- fw 回傳一組跨檔的修改。extension 先比對文件版本，再用一個 WorkspaceEdit 套用；版本變了就重算。
- 只用指令（沒有編輯器）時，fw 直接寫檔。
- 現有兩條直接寫檔的路，在編輯器裡也改成這樣：
  - D6 修改 `CMakeLists.txt`、`package.xml`；
  - adapter 修改型別的標頭（把 msg 加到 `FW_REGISTER_TYPE`）。

**BE6 編輯器不放規則。**
- 以下都來自 `fw spec check` 的推導：是否被迫成為 class、寫 device 的輸出、handler 矩陣可勾的格、從介面推出的角色（例如致動者）。
- 編輯器裡只有呈現用的對應，例如各種角色要畫成什麼符號。

**BE7 2b 的三級。** 永遠不刪 method 的本體。

| 級 | 修改 | fw 做的 |
|---|---|---|
| 自動 | 只動註冊的修改（選項、屬性、型別）；加埠；加 handler | 改註冊；替會用到新埠的 handler 加參數；為新 handler 加 method 空殼；補 `#include` 與建置檔 |
| 改註冊，並列出要手改的地方 | 刪掉本體有用到的埠；class 裡 trigger 與 latest 互換 | 改註冊與簽名，method 保留；列出位置，編譯器會指出用到的地方 |
| 拒絕，並說明做法 | function 與 class 互轉；改 kind；改 block 名稱 | 不改檔 |

另外：
- **只改有變動的段落**：一個埠的 tuple 或一個子句，其餘位元組不動。
- **新子句的位置**：插在同類子句的最後一個之後；沒有同類子句時，照標準順序找相鄰的位置。原因是 Ekf 這類檔案有自己的子句順序。
- **只在認得時改**（D6 的規則）：handler 的簽名只有在 class 內恰好有一個宣告、而且參數個數和舊的註冊對得上時才改。否則列出應有的簽名。
- **tokenizer 照前置處理器的切法**，逐個巨集處理，只有小括號能分組：
  - `std::map<int, double>` 放在型別的位置會被切開；
  - `INIT` 是 variadic，所以 `INIT(Foo{1, 2})` 是合法的。
- **讀不懂的註冊一律唯讀**，改由 manifest 顯示：使用者自己的巨集、被 `#if` 包住的子句、產生出來的檔案。
- **一個檔案可以有多個註冊**（`nav_ros.cpp` 有 4 個），用「檔案＋名稱」指定。

**BE8 改名。**
- 改埠名時，註冊裡的字串、`USES` / `EMITS`，以及下面所說的參照，在同一組修改裡一起改。
- C++ 的參數名不改，不重構本體。
- **參照由 fw 的解析器找**（和 `fw check` 同一個），依 block 的**型別**找，不用文字搜尋：
  - 範圍：專案裡每一個 `*.graph.yaml` 與 `*.tree.yaml`。
  - 實例：圖裡的實例名稱是使用者取的（`ekf`），型別寫在種類鍵裡（`algorithm: Ekf`）。block 名稱全域唯一，所以「型別相同」是精確的判斷。別的型別即使也有同名的埠，也不會被碰到。
  - 位置：在型別相同的實例上，參照只會出現在以下幾處：
    - 連線的端點，三種寫法都算，也包含 plugin 埠的 `scheme://...:port`；
    - taps 的 `output`；
    - block 底下以埠為鍵的設定：`queue`、`max_wait`、`input_timeout`、`watchdog`、`sim`、`topics`；
    - 樹檔裡 BT leaf 的鍵。
  - 每個參照記下精確的範圍，只替換埠名那一段，不重新輸出 YAML。做法同編輯器的 `rename`（`graph_edits.ts`），但端點改用 fw 的文法切。
- **確認找齊**：fw 先在記憶體裡套用修改，再重新解析一次。把舊名換成新名後，前後兩份解析結果（實例、連線、設定、綁定）必須完全相同，否則不改。只要有一個圖檔或樹檔解析不了，就拒絕改名，並指出是哪個檔。
- **layout 檔**（`*.graph.layout.json`）裡有兩處用到埠名：線的路徑以 `a.port -> b.port` 為鍵；group 露出的 pin 是 `blk.port` 清單。
  - 這個檔屬於編輯器，由編輯器照 fw 給的對照表更新。
  - 只用指令時不改：線會自動重排，露出的 pin 要重選，fw 會說明這一點。
- **只列出、不改**：
  - 舊的錄製檔：tap 的 topic 是 `/fw/tap/<框>/<block>/<埠>`；
  - viewer 存的面板：它以 topic 指向資料；
  - 專案外的圖檔，例如同一個 workspace 裡其他套件的圖檔。
- **改欄位名**（型別編輯器，2b）用同一套方法：依型別找、記精確範圍、重新解析確認。
  - **params 的欄位**：改 `config://` 檔裡的鍵。
    - 要改哪些檔，由連到這個型別的 params 埠的 `config://` 連線決定；`#/<路徑>` 也算在內。
    - 有 `KEY("k")` 的欄位，YAML 的鍵是 `k`，改 C++ 名稱時不必動 config 檔。
  - **hardware 的欄位**：改用到這個 struct 的 block 在圖裡的 `hardware: { 欄位: 項目 }`。
    - 原本靠同名對到 robot.yaml 項目的欄位，沒有寫出對應。改名時要在圖裡補上 `hardware: { 新名: 舊名 }`，讓對應保持不變；重新解析的比對會確認這一點。
  - **type 的欄位**：`data://` 裡存的檔案改不了，只能列出。
- 改 block 名稱，以及改型別本身的名稱（C++ 名稱或型別 ID），都屬於 BE7 的「拒絕」：這兩種都要動到許多檔案的 C++。

**BE9 型別編輯器。**
- 新建時涵蓋所有選項：
  - FW_PARAMS 的 `GROUP`、`PERSIST`、`APPLY`、`RANGE`、`DESC`、`KEY`、`UNIT`；
  - `VIEW`、enum；
  - COW / TILE 的成員；
  - `fw_save` / `fw_load` 的空殼；
  - 容器與巢狀的欄位。
- 修改既有的 struct（2b）只限本體全是 `T name [= init];` 的形式，也就是 `fw scaffold` 寫出的形式；其餘一律唯讀。
- FW_PARAMS 的預設值寫在兩處：成員的初始值與 `DEFAULT(...)`。兩處一起改；兩處原本就不一致時，不改。

**BE10 完整度測試。**
- 一個 ctest 讀 `include/fw/` 裡的每一個註冊巨集與關鍵字：
  - 子句；
  - 埠、handler、block、呼叫、週期的選項；
  - resource 的 `NONBLOCKING`；
  - 每一個 `FW_REGISTER_*` 與型別巨集。
- 每一個都要對應到 spec 的某個欄位。
- 依 Q2，例外只剩函式的本體：handler、`fw_save` / `fw_load`、validator、TypeAdapter 的轉換。這些由產生的空殼加 `// TODO:` 表示。
- 框架新增子句時，這個測試會失敗，直到 spec 與編輯器跟上。做法同 commands_doc。

**BE11 版本相容。**
- 編輯器打開時讀 `fw spec schema` 的版本：
  - 主版本不同：停用，並說明要更新 fw 或 Rebuild Container；
  - 次版本較新：照常使用，不認得的選填欄位由屬性面板照 schema 畫出。
- 編輯器只送 schema 裡列出的欄位。fw 拒收未知的 key（BE2）是最後一道防線。

**BE12 不完整的 spec。**
- 遇到不認得的型別，照 B1 寫成 `TODO_`，`fw spec check` 給警告（「X 存在之前編譯不過」），不算錯誤。
- `{cpp}` 的值只有建置時才檢查得到，面板上要標明。
- 差異測試（1.8）只對完整的 spec 要求：`check` 的判定等於「產生、編譯、載入」的判定。有未知型別的 spec，預期會剛好在 `TODO_` 那裡失敗。

**BE13 manifest 只加欄位。**
- `coalesce`（輸入）與 `watches_file`（fs plugin）寫進 manifest。descriptor 裡本來就有，只是 JSON 沒寫出來。
- `fw_manifest` 仍是 1，ABI 不變。

**BE14 畫布不變。**
- 畫布只放建置過的 block。附錄 F §4 的原則與 §6「草稿 block 不做」都不變。
- 編輯器裡還沒存檔的內容不是畫布上的草稿。
- 新建後照舊走 `Build now`，再放上畫布。

**BE15 移除問答的條件。** 每個入口在編輯器裡都有對應、並且在 e2e（真的 VS Code）裡證明過，才刪掉 `askNewBlock`、`askNewStruct`、`askNewHardware`。入口有：
- 圖的 New block…：algorithm、driver、device、parameters、type、hardware。不產生 C++ 的 tree、from the world 留在畫布的動作裡，不經過 block 編輯器。
- 樹的 New block…（BT leaf）。
- robot 節點的 New struct…。
- Create this block's source file：由連線預先填好埠。
- Write a TypeAdapter…。

## 3. 階段

每一步各自一個 commit，該 commit 的樹自己測過（照現行做法）。天數都是粗估，每個階段開始時重估。

### 第一階段：指令完整（約 17–28 天）

1.1 已核對：fs plugin 的生命週期回呼不在 manifest 裡（存在 thunk 表），改由標準答案 2 驗證，見 spec 草案 §4。`ON_FILE_CHANGED` 照 BE13 以 `watches_file` 加上。

| 步 | 內容 | 驗證 |
|---|---|---|
| 1.1 | spec 的 schema 草案（全部 kind、子句、選項）、`manifest_view`、指令名稱，見 [2026-11-30-plan-block-editor-spec.md](2026-11-30-plan-block-editor-spec.md)。經使用者確認後凍結，2a 之前不再升主版本 | 每個註冊都要表達得出來。範圍是 ekf_nav、`fw/tests` 與文件的範例，用原型 tokenizer 逐一對照（草案 §6） |
| 1.2 | `fw spec schema`、`check`，`fw scaffold --spec`；旗標轉成 spec | 舊旗標的輸出逐位元組不變（做法同 refactor 5.3 的新舊比對） |
| 1.3 | `fw spec show` 與 `list`（唯讀），先處理 scaffold 現在寫得出的子句：照前置處理器的切法、解析 `using`、`{cpp}`、一檔多個註冊、讀不懂時說明原因。放在產生之前，讓 1.4–1.6 每一步都有標準答案 2 | 標準答案 2、3，範圍是 ekf_nav、`tests/rules_pkg`、fixtures |
| 1.4 | 現有 kind 缺少的部分（見下方清單），產生與 `show` 一起做 | 標準答案 1、2；差異測試 |
| 1.5 | 新的 kind：fs plugin（`PREFIX`、`ONE_INSTANCE`、`ON_FILE_CHANGED`、`PARAMS`）；ROS 邊界 5 種，其中 `ROS_SERVICE_IN` 要有錯誤處理函式；mcap driver；file validator | 同上 |
| 1.6 | 型別：FW_PARAMS 的全部選項、`VIEW`、`FW_ENUM`、`FW_TILE_TYPE` / `FW_TILE_UNCHECKED`、`FW_COW_TYPE`、`fw_save` / `fw_load`（`.cpp`）；容器與巢狀欄位（需要一套型別文法）；專案自己的 `.msg`，含 `rosidl_generate_interfaces` 與 `package.xml` | 同上；`.msg` 要實際建置 |
| 1.7 | manifest 加上 `coalesce`、`watches_file`（BE13） | 讀取端（editor、`package_index`）照常運作 |
| 1.8 | 測試：BE10 的完整度測試；標準答案 1–3；差異測試（所有 spec 放進一個套件，一次建置）；嚴格性 | 每個新測試都先在故意弄壞的程式上失敗一次 |
| 1.9 | 文件：commands.md、tools.md、spec 的參考頁（中英文）；Claude skill | commands_doc |

1.4 拆成三步，各自提交（2026-11-30）：1.4a 埠與資源的選項；1.4b 照 spec 寫出 handler；1.4c CALLS、SERVES、OPTIONS。COALESCE 與 GUARANTEED 只用於 fs plugin，改到 1.5 和 fs plugin 一起做。

1.5 也拆成三步，各自提交（2026-11-30）：1.5a ROS 邊界五種與 mcap driver；1.5b fs plugin，含 COALESCE、GUARANTEED；1.5c file validator。

1.6 拆成四步，各自提交（2026-11-30，使用者確認設計，見 spec 文件 §0.4、§2 的「計畫 1.6」補充）：1.6a 欄位型別，以及埠的型別只給 `cpp`；1.6b params 與 hardware 的選項；1.6c type 的選項與 enum；1.6d msg 與 rosidl。

1.8 拆成三步，各自提交（2026-12-01，使用者決定，見 §6 的 1.8a 紀錄）：
- 1.8a：嚴格性，以及 BE10 的完整度測試；
- 1.8b：`manifest_view` 與標準答案 1，所有 spec 放進一個套件，一次建置；
- 1.8c：差異測試，並修正它找到的差異。

1.4「現有 kind 缺少的部分」：
- 子句：
  - `CALLS`、`SERVES`，各含 reply / serve handler；
  - `OPTIONS` 的 6 項；
  - `SYNC_TIMEOUT`、`ON_EOS`、`ON_ACTIVATE`、`ON_DEACTIVATE`；
  - algorithm 的 `ON_CONFIGURE` / `ON_CLEANUP`。
- 埠的選項：`QUEUE`、`MAX_WAIT`、`INIT`、`STREAM`、`COALESCE`、`GUARANTEED`。
- 其他選項：
  - resource 的 `NONBLOCKING`；
  - 週期的 `catchup`；
  - handler 的 `MAX_WAIT`；
  - 呼叫的 `MAX_INFLIGHT`、`TIMEOUT`。
- handler 的關係：`USES` 寫成 Optional；每個 handler 各自的 `USES` / `EMITS`。

### 2a：編輯器，新建（約 15–22 天）

#### 2a 現況盤點與前置缺口（對照 1.9 實作結果）

第一階段完成後（`fw_spec` `1.2`，19 種 kind、18 個物件、102 個鍵），在進入編輯器介面之前，核對 `fw/tools/fw/` 與 `fw/editor/` 現況，有以下前置缺口需在 `2a.1` 一併補齊：

1. **專案自己的服務 struct（`kind: "service"`）**：本節原已約定在 2a 開頭補入 spec（帶巢狀 `Request`、`Response`，註冊兩筆 `FW_REGISTER_TYPE`），依 BE2 升次版本為 `fw_spec` `1.3`，並讓 `fw spec show` 與 `list` 將成對註冊讀回為單一 `service` 項目（取代 1.6a 暫標為讀不懂的處理）。
2. **`fw spec check` 的即時檔案預覽與 `--stdin-files`**：
   - `spec.cpp` 目前只對 `show` 與 `list` 開放 `--stdin-files`，`check` 尚未支援（spec §3.3、BE5 原定支援）；當使用者剛修改未存檔的 `params/`、`types/`、`msg/` 時，`check` 需要讀到未存檔內容。
   - `derived` 目前只有檔名清單 `writes`，沒有產生的檔案文字；由 `fw` 把記憶體中已組好的檔案文字放進 `derived.files`（`{ "<相對路徑>": "<內容>" }`），編輯器即可在同一次 `fw spec check`（約 13 ms）拿到即時預覽，嚴守 BE1（編輯器不產生 C++）。
3. **`fw scaffold --spec` 的 `--json`**：spec §3.5 定了 `{ "wrote": [...], "added": [...], "left": [...] }`，`spec.cpp` 的 `scaffold_spec` 目前尚未解析 `--json`。
4. **`fw types --json` 的未建置 `.msg` 與服務型別清單**：
   - `types.cpp` 目前掃描未建置的 `params/*.hpp` 與 `types/*.hpp`，但未掃描專案尚未建置的 `msg/*.msg`；補上後，在型別編輯器剛建好的 `.msg` 不必先 `colcon build` 就能在埠型別選單選到。
   - `calls[].srv`、`serves[].srv`、`ros_service_in.srv`、`ros_service_out.srv` 需要服務型別選單，但 `fw types --json` 目前完全不列 `.srv` 與專案的 `service` struct；需在 `fw types --json` 補上 `services` 清單（`AMENT_PREFIX_PATH` 下 `share/<pkg>/srv/*.srv` 與專案自己的服務 struct）。

#### 2a 影響範圍（GitNexus impact 與原始碼盤點）

- **編輯器既有問答與入口**（GitNexus `impact("askNewBlock")` 為 `CRITICAL`，直接關聯 `GraphSession`、`TreeSession` 及測試套件）：
  - `fw/editor/src/new_block.ts`：`askNewBlock`、`askNewStruct`、`askNewHardware`、`scaffoldArgsOf` 將在 `2a.5` e2e 通過後移除；共用的純函式（`readTypes`、`typeLabel`、`UNITS`、`packageName`、`scaffoldAdded`、`buildNeeds`）保留並移至適當模組。
  - `fw/editor/src/block_ports.ts`：`scaffoldArgs(graph, block)` 改為輸出預填埠與 `device: true` 的初始 spec（`scaffoldSpec`）。
  - `fw/editor/src/graph_editor.ts`（`newBlock`、`newStruct`、`scaffoldNode`、`writeAdapter`）與 `tree_editor.ts`（`newBlock`）：改為開啟符號／型別編輯器面板。
  - 測試遷移：`test/unit.ts` 28 處（`askNewBlock` / `askNewStruct` / `askNewHardware` 25 處、`scaffoldArgs` 3 處）、`test/suite/editor.test.ts` 11 處、`test/suite/tree.test.ts` 7 處、`test/e2e/e2e.test.ts` 5 處。
  - 文件與腳本：`fw/docs/example/` 與 `fw/docs/en/example/` 共 18 頁（第 3、4、5、6、7、8、11、12 章與 `README.md`），外加 `concepts/` 3 頁、`reference/` 2 頁（中英對稱），以及 `fw/docs/tours/` 的 `lib.mjs` 與 `s03a`–`s11a` 腳本及 `ui-wizard-*.png` 截圖。

#### 2a 架構與模組設計

- **新增檔案（`fw/editor/`，不新增任何外部 npm 相依套件）**：
  - `shared/spec_protocol.ts`：extension host 與 spec 編輯器 webview 的雙向訊息型別（`ToSpecWebview`、`FromSpecWebview`）、JSON Schema 型別註記（`x-fw-version`、`x-fw-kinds`、`x-fw-clause`）、`fw spec check` / `list` / `show` 回傳結構。
  - `src/spec_client.ts`：封裝子行程呼叫 `fw spec schema --json`（快取並依 BE11 檢查主次版本）、`fw spec list --json --stdin-files`、`fw spec check --json --stdin-files`（帶 `AbortController` 取消過期請求）、`fw scaffold --spec - --json`、`fw types --json`。
  - `src/library_view.ts`：側邊欄原生 `vscode.TreeDataProvider`（視圖 ID `fw.library`，註冊於 `explorer`，做法同 viewer 的 `RecordingsView`）。
  - `src/spec_editor.ts`：管理符號編輯器與型別編輯器的 `WebviewPanel` 分頁、未存檔工作區文字收集（`--stdin-files`）、從符號編輯器切入「New type…」並在建好型別後回填該 pin、寫檔後的 `offerBuild`、D2 建立 `config/<name>.yaml`、以及建置後自動放上畫布（`addFromPalette`）。
  - `webview/spec_editor.tsx` 與 `webview/spec_editor.css`（打包為 `dist/spec_editor.js`、`dist/spec_editor.css`，加進 `esbuild.mjs` 與 `.vscodeignore` 允許清單）：
    - **符號畫面（Symbol View）**：頂端列（`kind`、`name`、`form` 切換與 `forced_by` 鎖定說明、致動者標記、目標路徑、Create / Create & Build）；中央 KiCad 式符號框（左側 `inputs` 依 `trigger` / `latest` / `sync` / `inout` 畫不同 pin 記號，右側 `outputs` 標示 `device` / `stream` / `guaranteed`，兩側皆可 `+` / `-` / 上下調整順序；下方外圍區放 `resources`、`calls`、`serves`、`params`、`srv`）；下方 `class` 專屬的 **Handler 矩陣**（列為 handlers、欄為埠，每格可勾項目完全取自 `derived.matrix`（BE6），並即時顯示 `derived.signatures`）。
    - **型別畫面（Type View）**：依 `kind`（`params`、`hardware`、`type`、`enum`、`msg`、`service`、`file_validator`）呈現欄位表（支援基本型別、多維 `T[]`/`T[N]`、型別 ID、`{id, cpp}`、陣列預設值、`{cpp}`）、`params` 群組表、`hardware` 從這張圖 `robot.yaml` 一鍵帶入項目（含數字 list）、`type` 的 `wire`/`adapter`/`view`/`cow`/`tile`/`store`、`msg` 常數與欄位表、`service` 的 `Request`/`Response` 雙欄位表。
    - **Schema 驅動屬性面板（Property Panel）**：選取 block 本體、pin、resource、call、serve、handler 或欄位時，依 `fw spec schema --json` 的 `$defs` 與 `x-fw-*` 繪出對應控制項（時間支援填 `20ms` 轉 ns 或切換 `{cpp}` 並標註「建置時才檢查」BE12；次版本多出的未知選填欄位自動依 schema 型別畫出，送出時只帶 schema 列出的鍵 BE11）。
    - **問題與檔案預覽區（Problems & Preview）**：`fw spec check` 的 `problems` 依 JSON pointer 直接標在對應 pin、矩陣格與欄位上（error 紅、BE12 warning 黃），右側／下方分頁顯示 `derived.files` 的完整預覽與 `derived.build` 建置變更。

#### 2a 分步與提交計畫

| 步 | 內容 | 驗證 |
|---|---|---|
| 2a.1 | CLI 準備：`fw_spec` 升 `1.3` 加入 `kind: "service"`（產生與 `show`/`list`）；`fw spec check --json` 補 `--stdin-files` 與 `derived.files` 檔案預覽；`fw scaffold --spec` 補 `--json`；`fw types --json` 補專案未建置 `msg/*.msg` 與 `services` 清單；同步更新 `spec.md`（中英） | `fw_spec`、`fw_spec_show`（標準答案 2）、`fw_spec_build`（標準答案 1）、`fw_spec_complete`、`spec_doc`；故意改壞測試 |
| 2a.2 | `spec_client`、BE11 版本相容檢查、側邊欄「庫（`fw.library`）」TreeView：列出 Blocks（合併 `fw manifest` 與 `fw spec list`，標明未建置／唯讀）、Types、Parameters、Hardware，各類提供 `+` 與點擊跳原始碼；建置與檔案變動時自動更新 | editor unit（主版本不符停用、次版本較新保留未知選填鍵、manifest + `spec list` 合併去重）；VS Code suite 驗證 TreeView 項目與跳轉 |
| 2a.3 | 符號編輯器（WebviewPanel）：13 種 block kind、左右 pin 圖形與順序調整、外圍 `resources`/`calls`/`serves`、照 `derived.matrix` 繪製的 class handler 矩陣與 `derived.signatures`、照 `fw spec schema` 生成的屬性面板、`fw spec check` 即時檢查與檔案預覽、建立 → `Build now` → 放上畫布（BE14） | editor unit（schema 控制項對映、時間單位 ↔ ns、問題路徑定位、CSP 零違規）；VS Code suite 以探針驗證各 kind 新建、被迫成為 class、矩陣勾選與寫檔 |
| 2a.4 | 型別編輯器（WebviewPanel / 巢狀子視圖）：`params`（含 `groups` 與建立後銜接 D2 寫 `config/<name>.yaml`）、`hardware`（含勾選 `robot.yaml` 項目）、`type`（`wire`/`adapter`/`view`/`cow`/`tile`/`store`）、`enum`、`msg`、`service`、`file_validator`；從符號編輯器 pin 選「New type…」建立後直接回填該 pin | editor unit 與 VS Code suite：7 種型別各自新建、從 pin 切入新建型別並回填、`params` 接續產生 YAML |
| 2a.5 | BE15 入口遷移與刪除舊問答：遷移圖的 `New block…`（保留 `tree` 與 `from the world` 在畫布動作）、樹的 `New block…`、robot 節點 `New struct…`、`Create this block's source file`（由 `wiredPorts` 預填埠與 `device: true` 開進符號編輯器）；補齊真實 VS Code e2e 證明每個入口後，刪除 `askNewBlock`、`askNewStruct`、`askNewHardware` 與舊問答單元測試 | `docker/test_all.sh --e2e`、`docker/test_editor.sh --all` 全部通過；確認 `new_block.ts` 不再有任何問答函式 |
| 2a.6 | 教學與截圖重做：重寫中英文範例教學共 18 頁及相關 `concepts/`、`reference/` 頁；更新 `fw/docs/tours/` 腳本與 `code.py`；在容器裡照「每一步顯示當時的檔案」實際走過並重截 `ui-*.png` | `spec_doc`、`commands_doc`、連結檢查；`tours` 全流程跑通且產出與 `examples/ekf_nav` 一致 |

### 2b：編輯器，修改（約 14–21 天）

#### 2b 設計要點與技術細節

1. **`fw spec check --edit` 與 `fw spec apply` 的協定（BE5、BE7、spec §3.6）**：
   - **既有檔案的即時檢查**：新增 `fw spec check --json [--stdin-files] --edit <檔案>[#<名稱>]`。相較於新建模式，它不因目標檔已存在而報 `/name: ... exists`，也接受一檔多註冊（如 `algorithms/io/nav_ros.cpp#nav_ros_out` 的 `file`），並對照原檔裡的舊註冊回報本次修改屬於 BE7 的哪一級（`level: "auto" | "listed" | "refused"`）與說明（`todo`），讓編輯器在按下套用前就能即時提示。
   - **套用指令**：`fw spec apply <檔案>[#<名稱>] [--json] [--stdin-files] [--edits] [--rename <舊>=<新>]... [--root <專案>]`：
     - 編輯器一律帶 `--edits --json --stdin-files`：stdin 送 `{ "spec": {...}, "renames": [...], "files": {...} }`，`fw` **不直接寫磁碟**，回傳 `{ "fw_spec_apply": 1, "level": "auto|listed|refused", "edits": [{ "file", "start": {"line", "col"}, "end": {"line", "col"}, "text" }], "creates": [{ "file", "text" }], "renames": {...}, "todo": [...], "unmodified_notes": [...], "problems": [...] }`。
     - **座標與編碼**：`edits` 以 1-based 行號與該行 UTF-8 byte 欄號（或同時附 UTF-8 byte offset）表示，extension 以 `Buffer` 換算成 VS Code 的 UTF-16 `Position`，避免檔案內含中文註解時位移錯位。
     - **版本比對與原子套用（BE5）**：extension 先核對所有受影響開啟文件的 `TextDocument.version` 與送出時一致，一致則組合成單一 `vscode.WorkspaceEdit` 一次套用（一次 Undo 即可跨檔還原 `.cpp`、`CMakeLists.txt`、`package.xml`、`*.graph.yaml`、`*.tree.yaml`、`config/*.yaml`）；若期間文件版本變了則重算。只在命令列單獨執行（不帶 `--edits`）時，`fw` 才直接以 `data::atomic_write` 寫檔。
2. **不猜改名（BE8 與 §0.5「框架不猜」）**：
   - 單純比對新舊 spec 無法區分「把 `imu` 改名為 `imu_raw`」與「刪掉 `imu`、新增 `imu_raw`」。編輯器為每個載入的既有埠與欄位保留原始名稱，使用者在該列改名時明確產生 `renames` 送給 `fw spec apply`（CLI 則用 `--rename old=new`）；沒列在 `renames` 的一律視為刪除與新增。
3. **局部改寫與標準答案 4（BE7、BE9）**：
   - 擴充 `spec_show.cpp` 的前置處理器 tokenizer，記錄每個註冊子句與每個埠 tuple、struct 每個成員與 `FIELD(...)` 的精確起訖範圍。
   - **未變動的子句、tuple、別名寫法（`cpp`）、時間寫法與註解逐位元組不動**；新增子句插在同類子句最後一個之後，無同類時依標準順序找相鄰位置。
   - Handler 簽名與空殼（BE7）：只在 class 內恰好找到唯一宣告且參數個數與舊註冊一致時自動更新簽名（第 1 級），否則不動簽名並在 `todo` 列出應有簽名與行號（第 2 級）；新增 handler 在 class 結尾 `};` 前插入帶 `// TODO:` 的空殼；**永遠不刪任何既有 method 的本體**。
   - 型別修改（BE9）：只接受本體全是 `T name [= init];` 的 struct（其餘唯讀）；`FW_PARAMS` 預設值同步改成員初始值與 `DEFAULT(...)`（兩處原本不一致時拒絕改該預設值）；`FW_COW_TYPE` 與 `FW_TILE_TYPE` 隨欄位增刪重排同步更新。
4. **跨檔參照搜尋與重新解析驗證（BE8）**：
   - 共用 `graph_file.cpp`、`tree_file.cpp`、`param_file.cpp` 解析器，新增參照範圍收集：
     - **埠改名**：掃描專案全部 `*.graph.yaml` 與 `*.tree.yaml`（任一檔解析失敗即拒絕改名並指出該檔）。只針對型別為該 block（或該 `fs_plugin` prefix、該 BT leaf）的實例，收集連線端點（含三種寫法與 `scheme://...:port`）、`taps` 的 `output`、實例下以埠為鍵的設定（`queue`、`max_wait`、`input_timeout`、`watchdog`、`sim`、`topics`）與樹節點的埠鍵。在記憶體套用替換後重新解析，驗證舊名代換成新名後的 `GraphSpec` / `TreeSpec` 完全相等；編輯器另依 `renames` 同步更新 `*.graph.layout.json` 的 `edges` 與 `exposed`。
     - **欄位改名**：`params`（無 `KEY` 覆寫時）依圖檔連到該型別埠的 `config://<path>[#/<scope>]` 更新對應 YAML 鍵並重解析確認；`hardware` 更新用到該型別 block 的 `hardware:` 鍵，若原本靠同名未寫對應則自動補上 `hardware: { 新名: 舊名 }` 並重解析確認；`type` 若有 `data://` 則列入 `unmodified_notes`。

#### 2b 分步與提交計畫

| 步 | 內容 | 驗證 |
|---|---|---|
| 2b.1 | `fw spec check --edit` 與 `fw spec apply` 骨架、BE7 第 3 級（拒絕）判定、局部範圍紀錄與**標準答案 4**（對無變動的 spec 套用後 0 edits、逐位元組不變） | 新 ctest `fw_spec_apply`：標準答案 4 跑過 `ekf_nav`、`rules_pkg`、`sample_ros_pkg`、`spec_cases.py` 全部可讀註冊；第 3 級拒絕案例與 mutation 測試 |
| 2b.2 | BE7 第 1、2 級（block 的局部改寫）：只改變動的子句與 tuple、新子句插入位置、唯一 handler 簽名更新、新 handler 加 method 空殼、刪埠保留本體並列 `todo`、補 `#include` 與建置檔 | `fw_spec_apply` 擴充第 1、2 級案例（含 `Ekf` 自定子句順序、overload 不誤改、刪埠與 trigger↔latest 互換），改後實際編譯確認 |
| 2b.3 | BE9 型別修改與 BE5 修改組統一：`params`（雙處預設值同步）、`hardware`、`type`（含加 `view`/`store` 寫 `.cpp`、既有型別加 `wire`+`adapter` 寫 `_ros.hpp`）、`enum`、`msg`；編輯器內的 D6 與畫布 `Write a TypeAdapter…` 全面改走 `WorkspaceEdit` 修改組 | `fw_spec_apply` 型別修改案例；editor unit 與 VS Code suite 驗證跨檔 `WorkspaceEdit` 與單步 Undo |
| 2b.4 | BE8 改埠名與改欄位名：`graph_file` / `tree_file` / `param_file` 精確範圍替換、記憶體重解析等價確認、解析失敗拒絕改名、`hardware` 同名補寫 `{ 新名: 舊名 }`、`unmodified_notes`、以及編輯器同步更新 `*.graph.layout.json` | 新 ctest `fw_spec_rename`（涵蓋三種連線寫法、`scheme://...:port`、同名埠不同 block 不誤改、壞圖檔拒絕、`params` `#/scope` 與 `KEY`、`hardware` 補對應）＋ editor layout 更新單元測試 |
| 2b.5 | 編輯器修改介面與入口：畫布右鍵 `Edit block…`、原始碼 `FW_REGISTER_*` / `FW_PARAMS` / `FW_HARDWARE` / `FW_ENUM` 上方 CodeLens、庫 TreeView 點擊開啟；讀不懂或外部套件時唯讀顯示（block 改用 manifest 呈現）並說明 `why`；利用 `where` 跳原始碼；外部文字變動時重跑 `show`；套用前顯示跨檔 Diff 與第 2、3 級說明 | editor unit 與 VS Code suite（三種入口、唯讀橫幅、外部改檔同步、Diff 與 `todo` 跳轉） |
| 2b.6 | 2b 端對端驗證與補齊測試：真實 VS Code e2e 涵蓋修改既有 block 並重編、跨檔改埠名、第 2 級提醒與一次第 3 級被拒絕的修改 | `docker/test_all.sh --e2e`、`docker/test_editor.sh --all` 全部通過 |

#### 安全性驗證計畫（Webview 與擴充功能安全準則）

2a 與 2b 新增 Webview 畫面與跨檔編輯路徑，實作與測試須逐項驗證以下安全要求：

- **XSS 防護與 DOM 渲染**：
  - Webview 一律使用 React JSX 自動跳脫呈現所有外部與使用者資料（名稱、`{cpp}` 運算式、原始碼預覽、Diff、`fw` 錯誤訊息、`robot.yaml` 說明）；**禁止**使用 `dangerouslySetInnerHTML`、`innerHTML`、`outerHTML`、`document.write`、`insertAdjacentHTML`。
  - 符號與 pin 圖示一律以 JSX `<svg>` 元件繪製；**禁止**在生產程式呼叫原生 `alert()`、`confirm()`、`prompt()`，或以 `console.log` 印出結構化工作區資料。
- **嚴格 CSP 與資產完整性**：
  - `spec_editor` 頁面沿用每次渲染隨機產生密碼學 `nonce` 的嚴格 CSP：`default-src 'none'; style-src ${webview.cspSource}; script-src 'nonce-${nonce}'; img-src ${webview.cspSource} data:; object-src 'none'; frame-ancestors 'none'`，不使用 `unsafe-inline` 或 `unsafe-eval`，不載入任何外部 CDN 資源（全數由 `esbuild` 本地打包）；VS Code suite 以 CSP 違規監聽（同 `cspViolations` / `breakPolicy` 探針）驗證 0 違規。
- **子行程執行安全**：
  - Extension host 一律透過既有的 `runFw`（`execFile` / `spawn`，不開 shell）搭配固定子命令清單執行 `fw`；spec 與未存檔文字一律經 `stdin` JSON（`--stdin-files`）傳遞，絕不拼接進命令列字串。
- **路徑邊界與防目錄穿越**：
  - `fw` CLI（`spec.cpp`、`spec_show.cpp`、`spec_apply`）與 extension host（`spec_editor.ts`）處理任何相對路徑（`spec.file`、`derived.writes`、`edits[].file`、`creates[].file`、`config://`）時，均須正規化後嚴格驗證位於 `<projectRoot> + path.sep` 之下（含結尾路徑分隔符，防止 `/ws/pkg-other` 前綴繞過），越界一律拒絕寫入。
- **不適用之獨立網頁後端項目說明**：
  - 編輯器為純 VS Code extension（§4.9：不開任何網路連接埠、無 HTTP 伺服器、無資料庫、無帳號密碼／Cookie／JWT 登入與檔案上傳端點），通訊僅限 VS Code `postMessage` 與本機子行程 stdio；若未來衍生獨立網頁後端，須另行補齊驗證、CSRF、TLS 與速率限制（程式碼保留 `TODO(security)` 註記備查）。

### 第三階段：驗證（約 2–3 天）

- 跑 `docker/test_all.sh --e2e`、`docker/test_editor.sh --all`、`isaac_smoke.sh s3/s5/s6/s7 --mock`。
- 教學裡所有受影響的步驟，在全新的容器裡從前一步的狀態走一遍。
- 重建 `fw-humble` 映像，並請使用者 Rebuild Container。
- 逐條核對 BE1–BE15，標成完成、偏離或缺少。偏離要經使用者同意。

## 4. 風險與對策

來源：2026-11-30 的風險報告與矛盾檢查。

| 風險 | 等級 | 對策 |
|---|---|---|
| manifest 不是註冊的無損紀錄：`INIT` 的值、`COALESCE`、`ON_FILE_CHANGED`、function / class、別名、時間的寫法、`USES` 的簡寫，以及預設值分不出有沒有寫 | 高 | BE2、BE3、BE13 |
| 編輯器與容器裡的 fw 版本錯開，新欄位被舊的 fw 默默忽略 | 高 | BE2 的嚴格、BE11 |
| `fw spec check` 與 `register.hpp` 各有一份 C++ 規則 | 中 | 差異測試（BE12、1.8） |
| 2b 改寫時保不住原文：子句順序、別名、註解 | 高 | BE7 只改有變動的段落；標準答案 4 |
| 型別編輯器要讀真正的 C++ struct | 高 | BE9 只接受簡單的形式 |
| 範圍大：第一階段最大；拿掉問答會牽動 unit 測試 29 處、e2e，以及教學 18 頁 | 中 | 每一步各自提交；schema 在 2a 之前凍結 |
| 2b 即時檢查時目標檔已存在（或一檔多註冊），一般新建用的 `fw spec check` 會直接報 `/name: ... exists` | 中 | `fw spec check` 新增 `--edit <檔案>[#<名稱>]`，略過自身存在檢查並接受原檔路徑 |
| 2b 單靠比對新舊 spec 分不出「改名」與「刪舊埠＋加新埠」 | 高 | 不猜：編輯器保留每個載入項目的原名，明確以 `renames`（CLI `--rename old=new`）傳遞 |
| C++ 以 UTF-8 byte offset 計算範圍，VS Code `TextDocument` 以 UTF-16 code unit 計算，檔案含中文註解時直接套用會錯位 | 高 | `edits` 回傳 1-based 行與 UTF-8 欄號（或由 extension 以 `Buffer` 換算 UTF-16 `Position`），測試必含中文註解案例 |
| 延遲 | 不是風險 | 在 fw-humble:0.1.0 裡實測：fw 啟動約 10 ms，`fw types --json` 與 `fw scaffold` 約 13 ms |

## 5. 待確認

目前沒有。（2026-12-01 D1–D5 已全部確認，移入 §1。）

## 6. 進度紀錄

- 2026-11-30：
  - 討論開始：New block 的問答已經不適合。
  - 使用者決定 Q1–Q4。
  - 完成風險報告。
  - 矛盾檢查找出 6 個矛盾、3 處錯誤、4 件未定義的事。使用者同意全部的修正：Q3 的修正、Q5–Q7，以及納入 §4.2、推翻 §1.1。
  - 寫成本計畫，尚未提交。
  - 使用者確認 Q7，並問參照怎麼判斷：BE8 補上找參照的方法、確認找齊的檢查，以及只列出不改的項目。
  - 使用者同意欄位改名也納入（Q8）。BE8 補上欄位改名，另外寫入兩點：靠同名對應的 hardware 欄位改名時要補上明確的對應；改型別本身的名稱屬於拒絕。
  - 計畫提交為 `d96af25`，README 的慣例另外提交為 `ed9dba4`，都在分支 `feat/block-editor` 上。
  - 1.1 開始：寫出 spec 的 schema 草案（[spec.md](2026-11-30-plan-block-editor-spec.md)）。用原型 tokenizer 對照 161 個檔，每個子句與選項都有對應的欄位。草案 §7 的 13 點待使用者確認。
  - 使用者確認 §7 的 13 點，schema 凍結為 `fw_spec` 1.0，指令名稱也一併確定。fs plugin 的生命週期回呼不在 manifest，改由標準答案 2 驗證（spec §4）。1.2 開始。
  - spec 草案的兩處更正：
    - 新型別的 TypeAdapter 寫在它自己的標頭裡（現在的 `--kind type --to` 就是如此），只有替既有型別加上時才另寫 `_ros.hpp`；草案原本寫成一律 `_ros.hpp`。
    - `fw spec check` 的輸出加上版本鍵 `fw_spec_check`，和 list、show 一致。
- 2026-11-30，1.2 完成：
  - **新增指令**：`fw spec schema [--json]`、`fw spec check [--json] [--root]`（spec 從 stdin 讀入）、`fw scaffold --spec <檔案或 -> [--root]`。
  - **一份 model、一個產生器**：旗標與 spec 都讀成同一個 request（`tools/fw/spec.hpp`），檢查與產生共用 `scaffold_block`、`scaffold_struct_request`。
    - 每條檢查的順序不變。
    - 對旗標，訊息逐字照舊。
    - 對 spec，另有自己的措辭，並附上 JSON 路徑。
  - **schema 表**：`spec.cpp` 的 `kKeys` 涵蓋 1.0 的每一個鍵，並記下 1.2 寫不寫得出來。它同時供嚴格讀取與 `fw spec schema` 使用。
  - **驗證**：
    - 新舊 fw 對照 103 種旗標用法，涵蓋每個 kind、每條錯誤、檔案已存在、沒有 package.xml、adapter。結果逐位元組相同；唯一的差別是 usage 多了 3 行（這是預期內的）。
    - ctest `fw_spec` 涵蓋 schema、嚴格讀取（38 種錯誤，各自對到路徑）、旗標規則的 spec 措辭（20 條），以及 15 組「旗標與 spec 產生相同的檔案」。它在兩處故意改壞的程式上都失敗過。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 179/179（含新的 `fw_spec`），editor unit 165，viewer unit 29。
  - **1.2 只做到這裡，其餘照計畫留到後面**：
    - 寫得出來的 kind：algorithm、BT 三種、device、driver、params、hardware、type。
    - handler 只接受 emergency，其他的照現在的寫法由埠推出（1.4）。
    - 型別的 `cpp` 尚未支援（1.3）。
    - 欄位型別只有 bool、int32、float64、string（1.6）。
    - 時間接受 ns，或寫成 `{cpp}`。
  - **`check` 這一版的範圍**：
    - 只回報第一個問題，同 scaffold 的檢查順序。
    - `derived` 有 actuator、form（含 forced_by）、writes、build；signatures 與 matrix 和 handler 一起在 1.4 做。
    - `--stdin-files` 和 `show` 一起在 1.3 做。
  - **行為上的差別**：
    - spec 沒寫 form、而觸發來源超過一個時，fw 會把它推成 class（spec §5）；旗標則仍然要明寫 `--class`。
    - spec 寫的 `file`、`namespace`、`id` 必須和 fw 產生的一致，不同時報「這個 fw 還寫不出來」。
    - `--kind adapter` 是在改既有的型別，留到 2b 的 apply，1.2 仍然只有旗標的寫法。
- 2026-11-30，1.3 完成：
  - **新增指令**：`fw spec show <檔案>[#<名稱>]`、`fw spec list`，都只讀不寫，接受 `--json`、`--stdin-files`、`--root`。
  - **讀法**：
    - 照前置處理器的切法：只有小括號能分組，跳過字串、字元、註解、原始字串、數字分隔符。
    - `#define` 的續行不算註冊。
    - 在 `#if` 裡的註冊讀不懂；include guard 不算 `#if`（它的下一個 directive 是 `#define` 同一個名字）。
    - 一個檔可以有多個註冊，用 `#name` 選其中一個。
  - **型別的解析順序**：內建 → `.msg` → fw 的訊息 → `fw types` → `using`（含別名宣告）→ 檔案的 namespace。檔案的寫法和 fw 寫出的不同時，保留在 `cpp`。
  - **能讀的範圍**：1.2 寫得出的 kind 與子句。handler 方面，讀所有形式相同的子句（ON、ON_SYNC、ON_PERIOD、ON_EOS、生命週期、ON_EMERGENCY、SAFE_STOP、ON_READ、BT 的四個）和它們的 USES、EMITS。
  - **讀不懂的會說明原因和負責的步驟**：
    - QUEUE、MAX_WAIT、INIT、STREAM、CALLS、SERVES、OPTIONS：1.4。
    - ROS 邊界、mcap、fs plugin、validator：1.5。
    - RANGE、DESC、GROUP、COW、TILE、ENUM、msg，以及其他欄位型別：1.6。
  - **check 與 show 共用輸出**：兩者用同一個 `SpecView` 和同一種 JSON 寫法。
    - check 的 spec 會列出 fw 推導出的 handlers。
    - 讀取 spec 時，接受「和推導結果相同」的 handlers，只比對 spec 寫了的欄位；和推導結果不同的 handler 回報錯誤，要到 1.4 才寫得出來。
  - **spec 文件的補充**：只有一個處理函式的 class 可以帶生命週期回呼，`handlers` 不列 `operator()`。這是讀 ekf_nav 的 SpeedPid 時發現的。
  - **驗證**：
    - 標準答案 2：18 種 spec（涵蓋每種寫得出的 kind 與形式）寫出後再讀回，結果等於 check 給的 spec；check 收回它自己給的 spec 時，結果不變。
    - 標準答案 3：
      - rules_pkg 的原始碼對照它建置出的 manifest，放在 ctest 裡。
      - ekf_nav 建置後做了一次對照：11 個 block、3 個 struct 都相符；35 個讀不懂，都屬於之後的步驟。
    - ctest `fw_spec_show` 涵蓋：標準答案 2 與 3、讀不懂的原因、不是註冊的東西、include guard、where、`#name`、`--stdin-files`、list、ekf_nav 的別名。它在兩處故意改壞的程式上都失敗過。
    - `fw_spec` 有兩條預期依 1.3 的行為更新：handler 是否接受，改由比對推導結果決定。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180（含新的 `fw_spec_show`），editor unit 165，viewer unit 29。
- 2026-11-30，1.4a 完成：埠與資源的選項，產生與 show 一起做。
  - **支援的選項**：
    - 輸入的 `QUEUE`、`MAX_WAIT`（只寫在埠上；寫在 handler 上的是 1.4b）、`INIT`（字面值，或寫成 `{cpp}`）；
    - 輸出的 `STREAM`；
    - 資源的 `NONBLOCKING`；
    - `read_write` 與 `fw::File`（參數寫成 `fw::File&` 或 `const fw::File&`；`NONBLOCKING` 的讀取寫成 `fw::Optional<fw::Read<T>>`）。
  - **規則照 `register.hpp` 與 `ports.md`**：
    - `QUEUE` 只能用在 trigger 或 sync 輸入；
    - device 的輸入用 `QUEUE`，這版還寫不出來；
    - 埠上的 `MAX_WAIT` 只能用在 algorithm 的 trigger 輸入；
    - `INIT` 只能用在 latest 輸入；
    - inout 埠的選項，這版還寫不出來；
    - `NONBLOCKING` 只能用在讀取，而且不能用在 `fw::File`；
    - `read_write` 只用於 `fw::File`，`fw::File` 不能是 write。
  - **一併補上**：
    - 新增規則：driver 的 `PARAMS(T)` 必須是 FW_PARAMS 結構。這是新加的編譯檢查抓到的落差：原本 `check` 會放行，產生的檔卻編譯不過。這條規則只套用在 spec，旗標的行為照舊。
    - `fw/File` 現在對應到 `fw::File`。用旗標寫 `--resource x=fw/File` 也一樣：以前寫成 `TODO_fw_File`，現在直接寫成 `fw::File`。這是刻意的改變。
  - **驗證**：
    - 標準答案 2 增加 6 個帶選項的 spec。標準答案 2 寫出的每個檔，凡是沒有 `TODO_` 的，都實際編譯過。
    - 標準答案 3 增加比對 queue、max_wait、init、stream、nonblocking、`fw::File` 是否和 manifest 一致。
    - ekf_nav 建置後一次性對照：21 個 block 相符（1.3 時是 11 個）。還有 25 個讀不懂，原因是 handler 上的 MAX_WAIT、OPTIONS、之後的 kind，以及 1.6 的型別。
    - `fw_spec` 增加 12 條選項規則的案例。
    - ctest `fw_spec_show` 在兩處故意改壞的程式上失敗過：漏寫 INIT，以及 QUEUE 的策略讀錯。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.4b 完成：照 spec 寫出 handler，產生與 show 一起做。規則寫在 spec 文件 §1.5 的補充。
  - **handler 照 spec 寫**：
    - method、triggers、uses（含 `optional`）、emits、`max_wait`、`catchup` 都照 spec 寫。
    - 沒寫的 uses、emits 就是沒有；沒寫 method 時用 fw 的名稱。
    - 沒有 handler 的觸發來源，fw 寫上自己的（1.2 起旗標的寫法）。device 的 open、close 只在 spec 完全沒寫 handlers 時補上。
    - handler 的順序由 fw 決定，與 spec 裡的順序無關。
  - **新增的子句與選項**：
    - algorithm 的 `ON_EOS`、`ON_CONFIGURE`、`ON_ACTIVATE`、`ON_DEACTIVATE`、`ON_CLEANUP`、`SYNC_TIMEOUT`；
    - device、致動者、BT leaf 的生命週期回呼；
    - `PERIOD` 與 `ON_PERIOD` 的 `catchup`；
    - handler 的 `MAX_WAIT`。
  - **`operator()`**（spec §1.1）：`form` 寫明 class、只有一個觸發來源、而且沒有為它寫 handler 時，寫成 `operator()`，致動者也可以。1.3 在這種情況會生出 `on_<埠>`，與 spec §1.1 不合，這次改正。
  - **fw_spec 1.1**（使用者確認）：輸入加上 `optional`，給 function 形式與 `operator()` 的 latest 輸入用。原因是 ekf_nav 的 SpeedPid 以 `fw::Optional` 接 `target`，1.0 寫不出來。
  - **`fw spec check` 的 derived**：
    - 加上 `signatures`，即寫進檔案的每個函式簽名；
    - 加上 `matrix`，即每個 handler 對每個埠可以勾的格。1.2 的紀錄說這兩項和 handler 一起做。
  - **show**：
    - 讀 handler 的宣告，判斷 latest 輸入是不是 `fw::Optional`。
    - 找不到宣告，或宣告有兩種寫法（overload）時，說明讀不懂的原因。
    - `CALLS`、`SERVES`、`OPTIONS` 標為 1.4c 才讀。
  - **規則**（照 register.hpp、device.hpp）：
    - 每種 block 能有的 handler 種類；每種至多一個，data 每個觸發埠一個；
    - uses 只能是 latest 輸入、BT 的 inout、資源；optional 只用於 latest；生命週期回呼不能用 inout；
    - `SAFE_STOP` 與 `ON_HALTED` 的 latest 一定是 Optional：沒寫時 fw 補上，寫 false 是錯誤；
    - 不送東西的 handler 不能 emits：緊急停止、`SAFE_STOP`、device 的 read 與 data、生命週期；
    - handler 的 `max_wait` 只用於 algorithm 的 data、sync handler，不能和埠上的同時寫；
    - method 不能重複；每個 latest 輸入、資源都要有 handler 用到，每個輸出都要有 handler 送出；
    - spec 有 handlers 而沒寫 form 時，form 是 class；寫明 function 則是錯誤。
  - **驗證**：
    - 標準答案 2 增加 11 個 spec，涵蓋上述每一項。
      - 每個寫出的檔都實際編譯過。
      - check 給的每個簽名都在寫出的檔裡。
    - 標準答案 3 增加比對：
      - uses 的 optional、handler 的 `MAX_WAIT`、`SYNC_TIMEOUT`、`catchup`；
      - function 與 `operator()` 輸入的 optional。
      - tests/rules_pkg 的 JointDevice 的 read 以 `fw::Optional` 接 params，這次也比對到了。
    - ekf_nav 重新建置後對照：
      - 21 個 block 相符，0 個問題。
      - SpeedPid 的 `target`（1.1）與 GpsLocal 的 `saved` 都讀成 Optional，和 manifest 一致。
      - Ekf 現在只剩 `SERVES`（1.4c）讀不懂。
    - `fw_spec`：
      - 增加 46 條 handler 規則與讀取的案例，以及 handler 照寫、`operator()`、device、簽名、矩陣的正向案例。
      - 1.3 有兩條預期依新語意更新。
      - Motors 的「旗標與 spec 相同」補上 uses。
    - 故意改壞五處，測試都失敗：
      - `SYNC_TIMEOUT` 的埠沒寫成 Optional：編譯檢查抓到；
      - optional 從錯的參數位置讀；
      - catchup 沒寫；
      - 簽名與寫出的不同；
      - device 的 read 被當成可以送出。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.4c 完成：`CALLS`、`SERVES`、`OPTIONS`，產生與 show 一起做。第一階段 1.4 到此完成。規則寫在 spec 文件 §1.4、§1.5、§1.6 的補充。
  - **呼叫與服務**：
    - `calls[]` 的 `name`、`srv`、`max_inflight`、`timeout`，`serves[]` 的 `name`、`srv`，handler 的 `call`、`serve` 都照寫。
    - `srv` 是 `.srv`；專案自己定義的服務 struct 要等 type 的 `cpp` 能寫（1.6）。
    - 每個呼叫埠、服務埠沒有 handler 時，fw 補上 `on_<埠>_reply`、`on_<埠>`。
    - handler 用到呼叫埠時，簽名第一個參數是 `fw::Context&`（spec §7 第 9 點），呼叫埠本身不產生參數。
    - 有 `calls` 或 `serves` 的 spec 是 class。
  - **`OPTIONS`** 的六項都照寫，放在註冊最後。規則：
    - `threads` 至少 1；
    - `FW_REENTRANT` 只用於 function 形式與 `operator()`；
    - `SYNC_EXACT` 與 `SYNC_SLOP` 互斥，而且要有 sync 輸入；
    - BT leaf 只有 `THREADS`。
  - **矩陣**加上呼叫埠與服務埠兩種欄。
  - **show**：讀 `CALLS`、`SERVES`、`OPTIONS`。reply、serve handler 的參數位置照 §1.5；`USES` 裡的呼叫埠不佔參數。
  - **驗證**：
    - 標準答案 2 增加 5 個 spec：呼叫與服務、fw 補上的 reply、function 形式與 class 的各項 options、BT 的 threads。每個寫出的檔都實際編譯過。
    - 標準答案 3 增加比對 calls、serves（`.srv` 的 request、response、`MAX_INFLIGHT`、`TIMEOUT`）、options、handler 的呼叫埠與服務埠、handler 的 `calls`。tests/rules_pkg 的 Caller 與 Server 也比對到了。
    - ekf_nav 重新建置後對照：23 個 block 相符，0 個問題；Ekf（`SERVES`）與 optimize（`OPTIONS`）現在也讀得懂。ekf_nav 剩下讀不懂的只有 1.5 的 kind 與 1.6 的型別。
    - `fw_spec`：
      - 增加 19 條呼叫、服務與 options 的規則與讀取案例；
      - 增加呼叫與服務的正向案例：簽名含 `fw::Context&`，矩陣含呼叫埠與服務埠；
      - 先前有 5 條預期依 1.4c 更新：calls、reply handler 的 call、options 現在寫得出來，MAX_WAIT 的訊息也多了 reply、serve。
    - 故意改壞四處，測試都失敗：
      - 會呼叫的 handler 少了 `fw::Context&`；
      - 沒寫 `MAX_INFLIGHT`；
      - show 漏讀 `THREADS`；
      - reply handler 的 optional 從錯的參數位置讀。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.5a 完成：ROS 邊界五種（`ros_input`、`ros_output`、`tf_output`、`ros_service_in`、`ros_service_out`）與 mcap driver，產生與 show 一起做。規則寫在 spec 文件 §1.1 的補充。
  - **產生**：
    - 只有註冊，沒有程式本體。例外是 `ROS_SERVICE_IN` 的 `on_error`，寫成 `void fn(fw::CallStatus, const std::string&, Srv::Response&)` 的空殼。
    - 檔案位置：ROS 邊界在 `algorithms/<名稱>/`，mcap driver 在 `drivers/<名稱>/`（spec §7 第 12 點）。
    - 一定連結 `fw::ros`。原本 `fw scaffold` 只在用到外部 ROS 套件時才補上它，這兩種 kind 不管型別都需要。
  - **規則**（照 ros_io.hpp、service.hpp）：
    - 服務一定要有 `.srv`；
    - 至少一個埠；
    - ROS output 的輸入都是 trigger，埠的選項這版還寫不出來（QoS 寫在圖上）；
    - TF output 的埠只能是 `TransformStamped` 或 `TFMessage`；
    - 埠的型別要能走 ROS：`fw types` 列為 in-process 的型別（fw 的數字與字串）與 `fw::File` 都不行。
  - **show**：
    - 讀這六種註冊。
    - 另外認得同一個檔自己註冊的型別：`FW_REGISTER_TYPE`、`FW_ENUM` 取它們寫的 ID；`FW_PARAMS`、`FW_HARDWARE` 的 ID 就是 C++ 名稱。`fw types` 只讀 `params/` 與 `types/`，寫在 `.cpp` 裡的註冊原本解析不出 ID。
  - **驗證**：
    - 標準答案 2 增加 7 個 spec，涵蓋六種 kind，服務有、沒有 `on_error` 各一。每個寫出的檔都實際編譯過。
    - 標準答案 3 從 rules_pkg 擴大到 tests/sample_ros_pkg，它有五種 ROS 邊界：
      - 增加比對 manifest 的 kind、TF、服務的 `.srv` 與 `service_error_reply`；
      - 照 BE3「只比能解析出的部分」，show 解析不出 ID 的型別不比 ID，例如測試環境裡沒有 fw 自己 manifest 的 `fw::BtStatus`。
      - 也因此發現上面那個型別解析的缺口，已補上。
    - ekf_nav 重新建置後對照：28 個 block 相符，0 個問題，含 sense_bag 與 nav_ros.cpp 的四個。ekf_nav 讀不懂的只剩 1.6 的型別（18 項）。
    - `fw_spec`：增加 4 條讀取與 10 條規則的案例，以及 ROS service in、mcap driver、ROS output 的正向案例。
    - 故意改壞三處，測試都失敗：
      - TF output 寫成 ROS output；
      - show 漏讀 `on_error`；
      - 拿掉 in-process 型別的檢查。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.5b 完成：fs plugin，含 `COALESCE`、`GUARANTEED`，產生與 show 一起做。規則寫在 spec 文件 §1.1 的補充。
  - **產生**：
    - fs plugin 一定是 class，寫在 `filesystem/plugins/<名稱>/`。
    - 子句：`PREFIX`、`ONE_INSTANCE`、`PARAMS`、`OUTPUTS`（含 `GUARANTEED`）、寫入埠的 `ON`（含 `QUEUE`、`COALESCE`）、`SERVES`、`ON_EOS`、生命週期、`ON_FILE_CHANGED`。
    - 每個回呼的第一個參數是 `fw::PluginContext&`，沒有 `USES`、`EMITS`，靠 `ctx.emit` 送出。
    - spec 沒寫 handler 時，fw 補上：每個寫入埠一個、每個服務埠一個；有輸出時再加一個 `on_configure`，在那裡讀檔並送出。和 device 的 open、close 一樣，`on_configure` 只在 spec 完全沒寫 handlers 時補。
  - **規則**（照 plugin.hpp、registry.cpp）：
    - `PREFIX` 必填，限小寫字母、數字與底線、以字母開頭，`bags` 是內建的；
    - 至少有一個輸出、寫入埠或服務埠；
    - 寫入埠是 trigger，而且要有 `QUEUE`；
    - `PARAMS(T)` 是 FW_PARAMS 結構，寫入埠不能叫 `params`；
    - handler 沒有 uses、emits；`ON_EOS` 要有寫入埠或服務埠；
    - `COALESCE` 只用於 plugin 的寫入埠，`GUARANTEED` 只用於 plugin 的輸出。
  - **show**：讀 `FW_REGISTER_FS_PLUGIN` 與上面每個子句。`ONE_INSTANCE` 是唯一沒有括號的子句。
  - **驗證**：
    - 標準答案 2 增加 4 個 spec：
      - 讀檔的 plugin，含 `GUARANTEED` 與 `ON_FILE_CHANGED`；
      - 寫檔的 plugin，含 `COALESCE`、`ONE_INSTANCE`、`PARAMS`、handler 的 `MAX_WAIT`、`ON_EOS` 與生命週期；
      - 只有服務埠與輸出、由 fw 補上 handler 的；
      - 只有寫入埠的。
      - 每個寫出的檔都實際編譯過。
    - 沒有任何建置出 manifest 的套件有 fs plugin，所以標準答案 3 沒有對象。改用 fw/tests 裡 5 個檔的 10 個 plugin 註冊：
      - show 要讀得懂每一個，或說明原因。`test_eos_fuzz.cpp` 的 FzRec 用了測試自己的巨集 `FUZZ_WQ`，show 說明了這點。
      - MapPlugin 與 Watched 逐項比對寫法。
      - manifest 的 `coalesce`、`watches_file` 在 1.7 才加上（BE13），所以這兩項目前只靠標準答案 2 驗證。
    - `fw_spec`：
      - 增加 5 條讀取與 14 條規則的案例；
      - 增加 plugin 的正向案例：derived、簽名、矩陣；
      - 先前有 4 條預期依新語意更新：fs plugin 與 `COALESCE` 現在寫得出來，「還寫不出來」改由 file validator 與 `cow` 代表。
    - show 的「說明原因」測試：原本拿 `COALESCE` 與 fs plugin 當「之後的步驟」，現在兩者都讀得懂；「之後的步驟」改由 FW_ENUM（1.6）代表。
    - 故意改壞四處，測試都失敗：
      - 沒寫 `COALESCE`；
      - show 漏讀 `GUARANTEED`；
      - 拿掉寫入埠要有 `QUEUE` 的規則；
      - show 讀不懂 `ONE_INSTANCE`。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.5c 完成：file validator，產生與 show 一起做。第一階段 1.5 到此完成。
  - **產生**：
    - 寫出 `std::string fn(const std::filesystem::path& file)` 的空殼（回傳空字串表示檔案沒問題），以及 `FW_REGISTER_FILE_VALIDATOR("名稱", &fn)`。
    - 檔案位置是 `types/<名稱>_validator.cpp`（spec §7 第 12 點）。
  - **規則**：
    - 名稱是圖上 `validate:` 寫的名字，也會寫進 C++ 字串與檔名，所以限字母、數字、`_`、`-`、`.`。框架本身沒有限制名稱。
    - `function` 沒寫時用「名稱（`-`、`.` 換成 `_`，轉小寫）加 `_ok`」；那不是 C++ 名稱時要寫明。
  - **show**：讀 `FW_REGISTER_FILE_VALIDATOR` 的名稱與函式。
  - `fw spec check` 的 `derived.signatures` 也給非 block 的 validator。
  - **驗證**：
    - 標準答案 2 增加 2 個 spec，一個寫明函式、一個用預設；寫出的檔都實際編譯過。
    - manifest 沒有記 validator，所以沒有標準答案 3。改要求 show 讀出 `fw/tests/test_files.cpp` 的兩個 validator。
    - `fw_spec`：增加 2 條讀取與 3 條規則的案例，以及預設函式名稱的正向案例。
    - 故意改壞三處，測試都失敗：
      - 註冊寫成另一個函式：編譯檢查抓到；
      - show 漏讀函式；
      - 預設的函式名稱改掉。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.6 的設計：先擬草案給使用者確認（照 §0.5），使用者同意。內容併入 spec 文件（§0.2–§0.4、§2、§3.3、§8），草案檔隨後刪除。
  - Q1：欄位型別保留檔案的寫法，寫成 `{id, cpp}`，`fw_spec` 升 1.2。
  - Q2：專案自己的服務 struct，1.6 只讓 block 以 `{"cpp": ...}` 引用；生成這種 struct 記在 2a 的型別編輯器（使用者：之後要能生成）。
  - 1.6 拆成四步：1.6a 欄位型別；1.6b params 與 hardware 的選項；1.6c type 的選項與 enum；1.6d msg 與 rosidl。
- 2026-11-30，1.6a 完成：欄位型別與型別的寫法，產生與 show 一起做。`fw_spec` 升 1.2。
  - **欄位**：
    - §0.4 的全部寫法：各種寬度的數字、`T[]`、`T[N]`（可以疊）、型別 ID（`.msg`、專案的 type、FW_PARAMS）。
    - `{id, cpp}` 保留檔案的寫法，例如 C 陣列 `double cov[9]`；只給 `cpp` 表示 fw_spec 沒有對應的寫法。
    - `default`、`init` 可以是 JSON 陣列，也可以是 `{cpp}`；整數照寬度檢查範圍。
    - 需要的標準標頭（`<array>`、`<cstdint>`、`<vector>`）與型別的標頭都會加上；`.msg` 型別的套件會補進建置檔。
  - **埠的型別**：`{cpp}` 與 `{id, cpp}` 照原樣寫。
    - 專案自己的服務 struct 寫成 `{"cpp": ...}`，include 由它的 `Request` 找。
    - ROS 服務的 `srv` 與 type 的 `wire` 只收 `id`。
  - **標準形式**：check 與 show 給出同樣的寫法。fw 認得的型別一律給 `id`；`cpp` 只在檔案的寫法和 fw 的不同時保留。
  - **warning（BE12）**：fw 叫不出名字的型別 ID，以及找不到標頭的 `cpp`。檔案照寫，`check` 的 `problems` 列出 `severity: warning`。
  - **show**：
    - 讀 C 陣列、一行多個成員、`{...}` 初始值。
    - `DEFAULT(...)` 的參數全部讀進來：`DEFAULT({1.0, 2.0})` 的逗號只有小括號能分組。這是寫測試時發現的。
    - 在另一個 struct 裡的 struct（服務的 `Request`、`Response`）會說明原因，並指向 2a。
    - 有 `fw_save`、`fw_load` 的 type 等 1.6c 才讀，不會讀成沒有 store 的 type。
    - 讀不懂的原因改為指向 1.6b、1.6c、1.6d。
  - **驗證**：
    - 標準答案 2 增加 4 個 spec：
      - 一個欄位齊全的 type：各寬度的數字、各種 list、兩種 C 陣列、只有 C++ 的欄位、`.msg` 與專案型別、FW_PARAMS；
      - 一個各型別帶預設值的 params；
      - 一個帶數字 list 的 hardware；
      - 一個用寫法指定埠型別、並呼叫專案服務 struct 的 algorithm。
      - 寫出的檔都實際編譯過。
    - 標準答案 3 加上 params 與 hardware：每個欄位的 YAML 鍵與型別都和 manifest 比對（sample_ros_pkg 的 2 個）。
    - ekf_nav 重新建置後對照：28 個 block、9 個 struct 相符，0 個問題。新讀得懂的有 EkfState、MotorCommand、KeyPose、LoopProblem、LoopResult、Scan。剩下 12 項都屬於之後的步驟：RANGE 7、DESC 1、COW 1、store 1、msg 2。
    - `fw_spec`：增加 25 條讀取案例，取代 2 條「還寫不出來」的舊案例；正向案例涵蓋欄位的標準形式、list 的值、埠的寫法、服務 struct、warning。
    - 故意改壞七處，測試都失敗：
      - C 陣列寫成 `double[9] c`；
      - C 陣列的維度順序反了；
      - 和 fw 寫法相同的 `cpp` 沒有拿掉；
      - show 沒看到 `fw_save`；
      - `int8` 收不下 -128；
      - 不給 warning；
      - list 的值不給成 JSON 陣列。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。第一次跑時 `threads` 失敗一次（執行期的時間檢查，和 fw 指令無關）；單獨重跑 5 次都通過，整個閘門重跑也通過。
- 2026-11-30，1.6b 完成：params 與 hardware 的選項，產生與 show 一起做。
  - **選項**：`RANGE`（`min`、`max`）、`DESC`、`KEY`、`UNIT`（params 的 unit 是任意一行文字）、`GROUP` 與它的 `PERSIST`、`APPLY(immediate)`。
  - **巢狀 FW_PARAMS**：欄位型別是它的 C++ 名稱，也可以是它的 list；`default` 只能是 `{cpp}`。
  - **規則**：照 spec §2.1、§2.2 的 1.6b 決定。
    - RANGE 兩個值一起給，`min ≤ max`，只能用在數字或數字的 list 上，`default` 要落在範圍內；hardware 沒有 RANGE，也沒有 GROUP。
    - 每個欄位在 YAML 裡的鍵不能重複。
    - 列了卻沒有欄位的群組是錯誤。
  - **順序**：同一群組的欄位排在一起，位置在該群組第一個欄位處；不屬於群組的欄位位置不變。`check` 一律列出每個群組。
  - **檔頭的說明**：「RANGE、DESC、GROUP 手寫」的提示只在 spec 沒給這些時才寫，所以旗標產生的檔不變。
  - **show**：讀 `GROUP(...)` 內的欄位、`RANGE`（不是兩個數字時說明原因）、`DESC`、`KEY`、`UNIT`，以及巢狀 FW_PARAMS 欄位。
  - **驗證**：
    - 標準答案 2 增加 2 個 spec：
      - 一個 params：兩個群組（一個帶 `PERSIST(never)`、`APPLY(immediate)`）、RANGE、UNIT、DESC、KEY、list 的預設值、巢狀的 FW_PARAMS；
      - 一個 hardware：DESC、KEY。
      - 寫出的檔都實際編譯過。
    - 標準答案 3：params 與 hardware 的每個欄位都和 manifest 比對：YAML 的鍵、型別、群組、預設值（以 YAML 解讀後比較）、範圍、單位、說明，以及群組的選項。
    - ekf_nav 重新建置後對照：28 個 block、17 個 struct 相符，0 個問題。8 個 params 與 hardware 全部讀得懂，其中的 RANGE、DEFAULT、UNIT、DESC 都和 manifest 相同。剩下 4 項屬於 1.6c（COW、store）與 1.6d（msg 2）。
    - `fw_spec`：增加 22 條讀取案例，取代 3 條「還寫不出來」的舊案例；正向案例涵蓋群組的順序與群組的列出。
    - 故意改壞七處，測試都失敗：
      - 同一群組的欄位沒有排在一起（第一次寫的改法讓 fw 當掉，雖然測試也失敗，但沒有證明什麼，改成讓群組照列、只是不排在一起再做一次）；
      - show 把 DESC 讀成 UNIT；
      - 沒寫 RANGE；
      - 預設值超出範圍也接受；
      - YAML 的鍵重複也接受；
      - 沒寫 `PERSIST(never)`；
      - show 漏掉欄位所屬的群組。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.6c 完成：type 的 `view`、`cow`、`tile`、`store` 與 enum，產生與 show 一起做。
  - **type**：
    - `view`：`VIEW(msg, &ns::fn)`，標頭宣告 `void fn(const T& t, Msg& out)`。
    - `store`：標頭宣告 `fw_save`、`fw_load`（加上 `<filesystem>`）。
    - view 與 store 的函式本體都寫在 `types/<name>.cpp`，`derived.writes` 列出兩個檔。
    - `cow`：`FW_COW_TYPE` 依序列出每個欄位。
    - `tile`：`FW_TILE_TYPE` 或 `FW_TILE_UNCHECKED`。
  - **enum**：`types/<name>.hpp`，namespace 內的 `enum class`，加上 `FW_ENUM`；ID 是 `<套件>/<Name>`。
  - **規則**：照 spec §2.3、§2.4 的 1.6c 決定。
    - view 和 wire 只能擇一；view 的 msg 是 `.msg`，函式在型別的 namespace 裡。
    - cow 至少要有一個欄位，不收 `string` 與 `T[]`；tile 的 checked 也要有欄位。
    - enum 有 1 到 24 個名稱，都是 C++ 識別字，不重複。
  - **fw types**：也從還沒建置的標頭讀 `FW_ENUM` 與它的名稱，和 `FW_REGISTER_TYPE` 一樣。原本 spec 剛寫出的 enum 拿來當欄位型別時，因為 fw types 不知道它而變成 `TODO_`；這是寫測試時發現的。
  - **show**：
    - 讀 `VIEW`、`FW_COW_TYPE`、`FW_TILE_*`、標頭裡的 `fw_save` 與 `fw_load`，以及 `FW_ENUM` 和它的 `enum class`。
    - 會說明原因的情況：`FW_COW_TYPE` 或 `FW_TILE_TYPE` 沒有依序列出全部成員；enum 指定了底層型別或明寫數值；FW_ENUM 列的名稱和 enum 不一致。
  - **驗證**：
    - 標準答案 2 增加 5 個 spec：
      - 一個 enum；
      - 兩個 tile（checked、unchecked）；
      - 一個帶 view、store 的 COW map，成員包括 enum、tile 與 `fw::TiledMap`；
      - 一個只有 store 的 type。
      - 寫出的每個檔（含 `.cpp`）都實際編譯過。
    - 標準答案 3：type 的 view 對 manifest 的 types，用作 resource 時的 `cow`、`store` 對 manifest 的 resource。
    - 沒有建置出 manifest 的套件有 enum，所以改要求 show 讀出 `fw/tests` 的 2 個 FW_ENUM；另外檢查還沒建置時 `fw types` 就列出 enum。
    - ekf_nav 重新建置後對照：28 個 block、19 個 struct 相符，0 個問題。Grid（COW、VIEW）與 PoseGraph（store）也和 resource 的 `cow`、`store` 比對過。剩下的只有 1.6d 的 2 個 msg。
    - `fw_spec`：增加 20 條讀取案例，另把「enum 還寫不出來」的案例換成 msg；正向案例涵蓋 view、cow、store 的 check 結果，以及 enum。
    - 故意改壞八處，測試都失敗：
      - 沒寫 `FW_COW_TYPE`；
      - show 把 view 的函式讀成 `&ns::fn`；
      - show 沒看到 store；
      - show 不檢查 `FW_COW_TYPE` 的成員順序（為此另外加了一個順序錯誤的案例）；
      - show 不比對 FW_ENUM 與 enum 的名稱；
      - cow 收了 `string` 欄位；
      - fw types 不讀還沒建置的 `FW_ENUM`；
      - checked 的 tile 寫成 `FW_TILE_UNCHECKED`。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。
- 2026-11-30，1.6d 完成：專案自己的 msg，產生與 show 一起做。第一階段 1.6 到此完成；fw_spec 1.2 的每個 kind 與鍵都寫得出來了。
  - **寫出**：`msg/<Name>.msg`，先寫常數、再寫欄位。欄位型別照 `.msg` 的寫法：基本型別、`string<=N`、`T[]`、`T[N]`、`T[<=N]`，以及同一個套件的 `<Name>` 或別的套件的 `<套件>/<Name>`。
  - **建置設定**，照 ekf_nav 的寫法：
    - `CMakeLists.txt`：
      - `find_package(rosidl_default_generators)` 與欄位用到的套件；
      - `rosidl_generate_interfaces(${PROJECT_NAME} msg/... DEPENDENCIES ...)`；
      - `rosidl_get_typesupport_target(own_msgs_target ...)`；
      - 在 `fw_add_blocks(LIBRARIES)` 加上 `${own_msgs_target}`。
      - 已經有 `rosidl_generate_interfaces` 時，只加檔案與 DEPENDENCIES。
    - `package.xml`：rosidl 的三行，以及欄位用到的套件。
    - `cmake_with` 加入 LIBRARIES 與 find_package 的兩段改成共用函式，旗標的結果不變。
  - **規則**：照 rosidl 檢查名稱（訊息、欄位、常數）、型別，以及常數的值與型別。
    - 同一個套件的訊息必須已經存在，訊息不能包含自己。
    - 欄位的預設值不做。
    - 別的套件的訊息不在 `fw types` 裡時給 warning。
  - **show**：讀 `.msg` 的常數與欄位，略過註解。欄位有預設值、字串常數沒有引號時會說明原因。`fw spec list` 也讀 `msg/` 裡的每個檔。
  - **驗證**：
    - **實際建置**（驗證資料夾的 `msg_build.sh`）：在 `fw new` 的專案裡用 spec 寫出兩個 msg，再 `colcon build`。
      - 一個 msg 含常數、`string<=16`、`int32[<=4]`、`float32[3]`、`geometry_msgs/Pose`；另一個用到前一個與 `builtin_interfaces/Time`。
      - 同一個專案裡另有一個埠是這些 msg 的 algorithm，以及一個以它為 VIEW 的 type。
      - 建置成功，`fw spec list` 讀懂每一個。
    - 標準答案 2 增加 2 個 msg（寫出再讀回）。另外在 ctest 裡檢查 `CMakeLists.txt` 與 `package.xml` 加上的每一行。這一項是規劃故意改壞時發現的缺口：原本只有實際建置會抓到漏寫 DEPENDENCIES。
    - ekf_nav 的兩個 `.msg`：show 讀出後交給 fw 再寫一次，內容和原檔相同（略過註解）。
    - ekf_nav 重新建置後對照：28 個 block、19 個 struct、2 個 msg 全部讀得懂，0 個問題。
    - `fw_spec`：增加 27 條讀取案例，並拿掉「msg 還寫不出來」的案例。schema 的測試改為檢查每個鍵與 kind 都寫得出來。正向案例涵蓋 msg 的 check 結果、同一個套件的寫法、warning。
    - 故意改壞七處，測試都失敗：
      - 自己套件的 `<套件>/<Name>` 沒改寫成 `<Name>`；
      - show 漏掉常數；
      - show 接受欄位的預設值；
      - 欄位名稱可以以 `_` 結尾；
      - 沒寫 DEPENDENCIES；
      - `package.xml` 沒寫 `member_of_group`；
      - `cmake_with` 拆分後漏掉加入 LIBRARIES（由 `fw_scaffold` 抓到）。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同（也驗證了 `cmake_with` 的拆分）。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29。第一次跑時 `threads` 又在同一個檢查失敗一次（和 1.6a 相同，與 fw 指令無關），整個閘門重跑通過。
- 2026-12-01，1.7 完成：manifest 加上 `coalesce` 與 `watches_file`（BE13）。`fw_manifest` 仍是 1，ABI 不變。
  - **寫出**（`fw/src/manifest.cpp` 的 `write_block`）：
    - 每個輸入在 `queue` 之後多一個 `coalesce`（`true` / `false`）；
    - 每個 block 在 `one_instance` 之後多一個 `watches_file`，即 fs plugin 有沒有 `ON_FILE_CHANGED`。
    - descriptor 本來就有這兩項，只是 JSON 沒寫出來。
  - **測試用的 fs plugin**：建置出 manifest 的套件原本都沒有 fs plugin，內建的 manifest 也沒有（`config://` 是工廠，不是註冊的 block）。`COALESCE` 只用於 fs plugin，所以兩個欄位原本都不會出現 `true`。使用者決定放在 tests/sample_ros_pkg（它本來就是給 manifest 測試用的）：
    - `filesystem/plugins/notes/notes.cpp` 的 `Notes`：`PREFIX("notes")`，寫入埠 `line`（`QUEUE(1, drop_oldest)`、`COALESCE`）與 `mark`（沒有 `COALESCE`），輸出 `count`（`GUARANTEED`），`ON_CONFIGURE`、`ON_FILE_CHANGED`。
    - 形狀照 `fw scaffold --spec` 產生的空殼，再填上本體：寫入時把一行附加到檔案，送出行數。
  - **讀取端照常運作**（計畫 1.7 的驗證）：
    - editor（`manifest.ts`）只讀它認得的欄位，不必改。editor unit 與 `test_editor.sh --all` 照常通過（見下）。
    - `package_index` 只讀 `kind`、`prefix`、`name`、`libraries`，不受影響。
    - `test_builtin`、`test_bt_register` 比的是子字串，不受影響。
  - **測試**：
    - `manifest`（`check_manifest.py`）：比整個輸入的地方加上 `coalesce: false`，`watches_file: false`。
    - `manifest_ros`（`check_manifest_ros.py`）：block 清單多了 `Notes`；它的 `prefix`、`watches_file: true`、`line` 與 `mark` 的 `coalesce` 分別是 `true`、`false`；其他 block 與內建的 block 都是 `false`。
    - `fw_spec_show` 的標準答案 3：
      - 也讀 `filesystem/` 底下（原本只讀 `algorithms`、`drivers`、`devices`、`types` 的第一層）；
      - 比對輸入的 `coalesce`、`prefix`、`one_instance`，以及有沒有 `file_changed` handler 對到 `watches_file`；
      - fs plugin 的生命週期回呼與 `file_changed` 不在 manifest 的 `handlers` 裡（spec §4），不比；
      - fs plugin 的 `PARAMS` 照 driver 的方式比；
      - 至少要比到一個 fs plugin。
    - `rules`：`tests/fixtures/rules/fw.json` 存的是整份 `fw manifest`，用 `check_rules.py --write` 重寫。差異只有新增的 13 個 `coalesce: false` 與 15 個 `watches_file: false`。
  - **驗證**：
    - 故意改壞兩處，測試都失敗。manifest 的改動要等測試套件重新建置才看得到，所以驗證資料夾的執行器多了 `TARGETS`，這兩處都整個重新建置：
      - `coalesce` 永遠寫 `false`：`manifest_ros` 與 `fw_spec_show`（標準答案 3 的 `Notes.line: coalesce`）失敗；
      - `watches_file` 永遠寫 `false`：`manifest_ros` 與 `fw_spec_show`（`Notes: watches_file`）失敗。
    - ekf_nav 重新建置後對照：28 個 block、19 個 struct、2 個 msg，0 個問題。`oracle3_nav.py` 也比對 `coalesce` 與 `watches_file`（ekf_nav 沒有 fs plugin，全部是 `false`）。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 180/180，editor unit 165，viewer unit 29（第一次就通過）。
    - `docker/test_editor.sh --all` 全部通過：e2e 的 editor 15、viewer 1，VS Code 裡的 viewer 8、editor 92。
      - 前兩次跑時，e2e 的「a group's device」在同一步失敗。原因是 `fw-editor-cache` 裡留著舊的增量建置，不是程式：main 的樹完整重建後通過；1.7 的樹複製一份、把每個檔的時間更新後完整重建，全部通過。
      - 用 `git archive` 或改寫檔案做對照時，檔案時間比快取裡的目的檔舊，ninja 不會重新編譯，結果會混用兩棵樹。做對照要用時間更新過的副本。
- 2026-12-01，1.8a 完成：嚴格性與 BE10 的完整度測試。這一步只加測試，fw 的程式沒有改。
  - **1.8 的決定**（使用者，2026-12-01）：
    - 拆成三步，見 §3。
    - `manifest_view` 放在 fw 裡，是 `fw spec check --json` 的 `derived.manifest`，內容是這個 block 在建置後的 manifest 裡應有的樣子（1.8b）。
      - 標準答案 1 與 3 都拿它和實際建置的 manifest 比。
      - 2a 的 symbol 預覽也可以用它，照 canvas 的畫法畫出還沒建置的 block。
    - 差異測試只是測試，fw 裡不加測試專用的路。使用者先問了「這是測試而已？」才選。它用三組語料（1.8c）：
      1. check 接受、沒有 `TODO_` 的 spec，全部放進一個專案，用 colcon 實際建置一次並載入，再做標準答案 1；
      2. 已經能編譯的註冊（fw/tests、測試套件、ekf_nav），經 show 讀出後，check 不得報錯；
      3. compile_fail 的每個案例，show 讀得懂的，check 必須報錯。
    - 試跑第 2 組時，找到四處 check 與 `register.hpp` 不一致。四處都在 1.8c 修：
      - ① test_bt_register 的 MoveTo：`bt_stateful` 加上 `OPTIONS(THREADS(4))` 能編譯，但 check 說 options 不適用於 `bt_stateful`；
      - ② test_device 的 Lamp：algorithm 有 `SAFE_STOP`，卻沒有寫 device 的輸出，能編譯也能執行，spec 卻寫不出來。改成：algorithm 可以有 safe_stop handler 而沒有 device 輸出，算是不寫 device 的致動者，`SAFE_STOP` 的 EMITS 是空的；
      - ③ 用 `using Trigger = std_srvs::srv::Trigger` 寫的 ROS service：show 給出 srv 的 `cpp`，check 卻拒收。改成：ID 已經解析出來時，show 只給 ID；
      - ④ 只有 latest 輸入的 function：check 沒有任何警告，fw 卻寫出 `PERIOD(TODO_period)`。改成：check 給 warning（BE12）。
    - 試跑時也看到：
      - show 給的 spec 帶著 `file` 與 `namespace`，要先拿掉再送 check；
      - 寫著「not written by this fw yet」的錯誤，是產生程式還寫不出來，不是規則；
      - test_bt_register 的 bt_queue、test_sync 的 SyncOnly 能編譯，但載入時被 `validate.cpp` 擋下，check 也拒絕，兩邊一致。
  - **spec 的語料**：標準答案 2 的 66 個 spec 從 `check_fw_spec_show.py` 搬到 `fw/tests/spec_cases.py`。
    - 標準答案 2 與完整度測試共用這份語料，1.8b 的建置也會用到。
    - `T` 跟著搬過去。兩支腳本都設了 `sys.dont_write_bytecode`，避免在原始碼樹留下 `__pycache__`。
  - **完整度測試**（新的 ctest `fw_spec_complete`，`check_fw_spec_complete.py`）：
    - 從 `include/fw` 依類別讀出關鍵字，`detail` 底下的標頭除外。共 18 類、95 個：
      - 子句 28 個；
      - 埠的選項 6 個、block 的選項 6 個、呼叫的選項 2 個、handler 的選項 4 個、週期的選項 1 個；
      - 觸發方式 4 種；
      - resource 的存取 3 種、`NONBLOCKING`；
      - QUEUE 的兩種 policy、MAX_WAIT 的 `fw::unbounded`；
      - FW_PARAMS 的項目，欄位與 group 的選項，以及它們的值（`PERSIST`、`APPLY`）；
      - type 的 `VIEW`；
      - 專案會寫的 `FW_` 巨集 23 個。
    - 巨集自己的輔助（`FW_DETAIL_`、`FW_PP`、`FW_IS_` 等）、ABI 標記與功能偵測不算關鍵字。
    - **規則**：每一個關鍵字，都要出現在 `fw scaffold --spec` 替語料裡某個 spec 寫出的註冊裡（註解與字串不算）。寫出的檔再由標準答案 2 讀回，所以 spec 寫得出、show 也讀得回。
    - fw 不寫出的預設值列在清單裡，目前只有 `PERSIST(ask)`：group 的 persist 預設就是 ask。
      - 測試確認 show 讀得出手寫的 `PERSIST(ask)`。
      - 若之後有 spec 寫出它，測試會要求把它從清單拿掉。
    - 每一類至少要讀到一個關鍵字，否則代表讀標頭的寫法已經對不上。
    - 函式本體（handler、`fw_save` / `fw_load`、validator、TypeAdapter 的轉換）不是巨集也不是關鍵字，照 Q2 由空殼的 `// TODO:` 表示。
  - **嚴格性**（`fw_spec` 新增一段）：情況依 `fw spec schema --json` 產生，schema 多了 key 也會跟著試。
    - 試四類，共 611 個情況，每個都要在正確的路徑、說出正確的原因：
      - 每種物件放一個不認得的 key；
      - 每個 key 給另一種 JSON 型別的值；字串清單另外試 `[3]`；
      - 每個必要的 key 拿掉；
      - spec 層的每個 key，放到每一種不適用的 kind。
    - 有些 key 只在特定情況才讀，測試替它們補上情況：handler 的 `period` 屬於 period handler，`init` 屬於 type 的欄位，RANGE 兩端都要給。
  - **驗證**：
    - 故意改壞 6 處，新測試都失敗：
      - include/fw 多一個子句、多一個埠的選項：`fw_spec_complete` 失敗；
      - scaffold 不再寫 `ONE_INSTANCE`：`fw_spec_complete` 失敗；
      - group 接受不認得的 key、use 的 `optional` 不檢查型別、enum 接受任何 spec 層的 key：`fw_spec` 失敗。group 這一處，原本手寫的情況抓不到。
    - fw 的程式沒有改，所以這一步沒有重跑新舊旗標對照與 ekf_nav 的標準答案 3。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 181/181（多了 `fw_spec_complete`），editor unit 165，viewer unit 29（第一次就通過）。
- 2026-12-01，1.8b 完成：`manifest_view` 與標準答案 1。語料寫進一個套件，建置一次。
  - **`manifest_view`**（`fw/tools/fw/spec.cpp`，照使用者的決定放在 fw）：`fw spec check --json` 的 `derived` 多了 `manifest`。
    - 內容是這個 block 建置後在 manifest 裡的那一筆，形狀和 `write_block` 寫的相同；由 check 推導後的 spec 算出，所以 fw 補上的 handler 也在裡面。
    - 照 spec §4 的表對映，例如：
      - function 與 `operator()` 隱含的那個 handler；
      - sync、`SYNC_TIMEOUT`、緊急停止都是 data handler；
      - device 的 read 是 period handler，週期是 device 的；
      - `SAFE_STOP` 送出寫 device 的輸出；
      - BT 的 inout 埠在 uses 裡記成 optional；
      - fs plugin 的生命週期回呼不列，`ON_FILE_CHANGED` 寫成 `watches_file`；
      - mcap driver 有一個 `params` 輸入，型別是 `fw::ros::McapPlay`；
      - 呼叫沒寫時，`max_inflight` 是 1、`timeout_ns` 是 1 s。
    - 只給 spec 決定得了的部分：只給 `cpp` 的型別、resource 的 `cow` 與 `store`、`source`、ROS 埠的 `defaults` 都不給；以 `{cpp}` 給的值照原樣放，不比對（spec §4 的 1.8b 補充）。
  - **比對**：`spec_cases.py` 的 `manifest_differences` 只比 `derived.manifest` 有的鍵。埠、呼叫、服務依名稱比，handler 依 kind 與名稱比，handler 的 uses 依埠比，名稱的清單不管順序。
  - **標準答案 1**（新的 ctest `fw_spec_build`，`check_fw_spec_build.py`）：
    - 把建置目錄的 fw 安裝到暫存資料夾，專案照常用 `find_package(fw)` 找到它；
    - 語料寫進一個 `fw new` 的專案，用 colcon 建置一次，包含專案自己的兩個 msg（rosidl）。這就是 spec §2.4 說的常駐建置測試；
    - 寫出 `TODO_` 的 spec 不放進建置（BE12），目前只有 Todo；
    - 建置時 `fw_add_blocks` 會載入函式庫寫出 manifest，所以註冊不起來的 block 會讓建置失敗；
    - 47 個 block 全部和寫檔前 check 給的 `derived.manifest` 相同；block 的埠用到的 params struct（Gains）也在 manifest 的 params 裡，欄位相同。
    - 約 17 秒。
  - **標準答案 1 第一次跑就找到一個差異**：語料的 DevH 是 period 帶 `catchup` 的 device。check 接受、檔案也能編譯，但載入時 `device.hpp` 拒絕：「PERIOD has no catchup: a reading is taken now, a missed one is gone」。
    - check 現在也拒絕，路徑是 `/period/catchup`（`scaffold.cpp` 的 device 規則）；`fw_spec` 加了這個情況；
    - DevH 改成不帶 `catchup`；
    - spec §5 的 device 規則補上這一條。
    - 這正是 BE12 說的「check 的判定等於產生、編譯、載入的判定」。1.8c 的差異測試會再從另外兩組語料找。
  - **標準答案 3 改用 `derived.manifest`**（`fw_spec_show`）：
    - show 讀出的 spec 拿掉 `file`、`namespace`，在另一個空專案裡交給 check（原始碼所在的專案裡可能已經有同名的檔），再比對 `derived.manifest` 和建置後的 manifest；
    - 原本測試裡手寫的 block 對照（約 100 行）刪掉了。params、hardware 與 type 照原樣比；
    - rules_pkg 15 個、sample_ros_pkg 28 個 block 第一次就全部相同。
  - **驗證**：
    - ekf_nav 的標準答案 3（驗證資料夾的 `oracle3_nav.py` 也加上 `derived.manifest`）：28 個 block 經 `derived.manifest` 比對全部相同，0 個問題。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。旗標寫不出 `catchup`，所以新的 device 規則不影響旗標。
    - 故意改壞 3 處，都失敗：
      - `manifest_view` 把 inout 的 use 記成不是 optional：`fw_spec_build` 失敗（Leaf、Go、LeafH）。測試套件沒有 inout 埠，所以只有標準答案 1 抓得到；
      - 呼叫沒寫 `TIMEOUT` 時給 2 s：`fw_spec_build` 失敗（SvcFill、Spelt）。測試套件唯一的呼叫（rules_pkg 的 Caller）寫了 `TIMEOUT(100ms)`，所以標準答案 3 沒抓到；
      - device 的 `catchup` 又放行：`fw_spec` 失敗。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 182/182（多了 `fw_spec_build`），editor unit 165，viewer unit 29（第一次就通過）。
- 2026-12-01，1.8c 完成：差異測試，並修正它找到的差異。**1.8 完成。**
  - **差異測試**（新的 ctest `fw_spec_diff`，`check_fw_spec_diff.py`）照使用者的決定只是測試，fw 裡沒有為它加任何東西。三組語料：
    1. **check 接受的，能建置並載入**：由 1.8b 的 `fw_spec_build` 建置整份語料。這裡另外確認 check 給 warning 的 spec（Todo、Idle）編譯失敗，而且每個錯誤都在 `TODO_` 那裡：訊息提到 `TODO_`，或指到寫出的檔裡有 `TODO_` 的那一行（BE12）。
    2. **能編譯、能載入的，check 接受**：fw 的測試、三個測試套件與 ekf_nav 的每個註冊，經 show 讀出（拿掉 `file`、`namespace`）後交給 check。
       - 每個套件在以它命名的專案裡讀與查（rules、sample、ekf_nav），所以它們的型別 ID 也真的查到；fw 的測試在 `proj` 裡。
       - 506 個接受；23 個是「not written by this fw yet」，全部是 fw 測試裡不屬於任何套件的型別 ID；56 個 show 讀不懂；2 個能編譯但載入時被拒（test_bt_register 的 bt_queue、test_sync 的 SyncOnly），check 也拒絕。
    3. **不能編譯的，check 拒絕**：compile_fail.cpp 與 ros_compile_fail.cpp 的 106 個案例，每個只留它自己的分支（其他案例的行變成空行），show 讀得懂的交給 check。
       - 56 個案例（57 個註冊）拒絕：錯誤，或 `TODO_` 的 warning；
       - 26 個 show 讀不懂並說明原因（拼錯的字、自己的巨集、只有 FW_COW_TYPE 或 tile 成員的案例等）；
       - 24 個失敗之處是 fw 自己寫的 C++，check 接受，列在 `FW_WRITES` 並寫明原因：簽名或回傳型別、handler 是 class 的成員、`operator()`、fw 補上的 handler（tick、halted、read）與 halted 的 Optional、埠寫在 INPUTS 還是 ON（spec §7.1）、型別本身不能複製。其中 22 個再由 fw 從同一份 spec 寫出檔案並編譯，全部通過；另外 2 個有不認得的型別（warning），不編譯。
  - **修正 1.8a 試跑找到的四處**：
    - ① `options` 也適用於 `bt_stateful`（`kKeys`）。spec §1.1 本來就寫「同 bt_action」，是程式漏了；產生程式本來就會寫。
    - ② algorithm 給了 `safe_stop` handler、卻沒有寫 device 的輸出，也是致動者，`SAFE_STOP` 不送東西（test_device 的 Lamp）。
      - check 照致動者的規則檢查它：要有命令，可以有 `watchdog`、`emergency`，不能有 `eos`；
      - 產生程式沒有輸出時不寫空的 `OUTPUTS()`；
      - 「emergency 與 watchdog」的錯誤訊息也說明可以給 `safe_stop` handler。
      - 只有 spec 會這樣，旗標不受影響。
    - ③ show 讀 ROS service 時，`srv` 解析出 ID 就只給 ID，不留檔案的寫法（test_ros_services 用 `using Trigger = ...`）。它的 C++ 由 fw 寫，check 只收 ID。
    - ④ fw 寫出的每個 `TODO_` 都有 warning，在沒給的那一處（spec §3.3 的 1.8c 補充）：
      - function 沒有東西啟動它，路徑 `/period`；
      - 幾個輸入裡沒給角色的，`/inputs/N/role`；
      - 沒給存取的 resource，`/resources/N/access`；
      - 沒給型別的埠，`.../type`；
      - 其他 `TODO_` 一律在 `""`。
      - 原本只有 ④ 的 `TODO_period`，同一類的其他三處一起做了。
      - 只有 spec 會給 warning，旗標的輸出不變。
  - **語料**多了三個 spec：MoveOpt（`bt_stateful` 的 options）、Lamp（不寫 device 的 SAFE_STOP）、Idle（沒有東西啟動的 function，寫出 `PERIOD(TODO_period)`，不放進建置）。
    - 標準答案 2 改成：check 不能有錯誤；有 warning 若且唯若寫出的檔有 `TODO_`。
    - `fw_spec_build` 現在建置 49 個 block，MoveOpt、Lamp 也和 `derived.manifest` 相同。
  - `fw_spec` 加上手寫的情況：`bt_stateful` 的 `OPTIONS(THREADS)` 可以、`reentrant` 不行；Lamp 是致動者，SAFE_STOP 不送東西；只有 safe_stop 的 algorithm 可以有 watchdog；三種 `TODO_` 的 warning 與路徑。嚴格性的情況變成 610 個，因為 `options` 多適用一種 kind。
  - **驗證**：
    - 故意改壞 6 處，`fw_spec_diff` 都失敗，而且是三組語料各自的檢查失敗：
      - 拿掉四項修正中的任一項：①（MoveOpt 與 test_bt_register 的 MoveTo）、②（Lamp 與 test_device 的 Lamp；另外兩個 FW_WRITES 案例 emergency_returns_void、safe_stop_signature 也被拒）、③（test_ros_services 的三個）、④（Todo、Idle 不再有 warning；compile_fail 的 no_trigger 被接受）；
      - check 太鬆：只有一個 sync 輸入也接受（compile_fail 的 on_sync_one_port）；
      - check 太嚴：每個 `INIT` 都拒絕。語料的 5 個 spec 與 fw 測試裡能編譯的註冊都報出失敗（輸出只看前 12 行，fw 測試的至少 7 個）。
    - 第一次改壞時，有三處讓第 1 組在 check 拒絕語料後讀不存在的 `derived` 而中止，第 2、3 組沒跑到。中止不算數：改成記下錯誤、繼續跑，再改壞一次，三組都報出失敗。
    - ekf_nav 重新建置後，標準答案 3 經 `derived.manifest` 比對 28 個 block，0 個問題。
    - 新舊 fw 對照 103 種旗標用法，仍然逐位元組相同。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 183/183（多了 `fw_spec_diff`），editor unit 165，viewer unit 29（第一次就通過）。
- 2026-12-01，1.9 完成：文件與 Claude skill。**第一階段完成。**
  - **使用者的決定**（2026-12-01）：
    - 參考頁寫完整，另加一個 ctest 確認它跟得上 schema；
    - Claude skill 以 spec 為新建的主要方式，簡單的情況仍可用旗標。
  - **spec 的參考頁**（新增 `fw/docs/reference/spec.md` 與 `fw/docs/en/reference/spec.md`）：
    - spec 是什麼、五個指令、一個從寫 spec 到產生檔案的例子；
    - 外層的每個鍵、它適用的 kind、新檔的位置；
    - 每種 kind 的註冊、形式與可以有的部分，致動者、ROS 邊界、fs plugin、msg 的說明，以及形式怎麼決定；
    - 型別與數值、欄位的型別；
    - 輸入、輸出、資源、呼叫、服務、handler、uses、週期、選項、佇列、提示、欄位、群組、view、常數，各一張鍵的表；
    - 四個指令的輸入與輸出，包括 check 的 `derived`（其中的 `manifest`）、show 的 `where` 與 `why`；
    - 嚴格與不完整（每一種 `TODO_` 的 warning 在哪裡）、版本、ekf_nav 的 WheelMotors。
    - 例子的輸出都是當下的 fw 實際跑出來的。
  - **新的 ctest `spec_doc`**（`check_spec_doc.py`）：`fw spec schema --json` 的每個物件，在中英兩頁各有一個以反引號寫出它的標題，下面「鍵／Key」表的第一欄剛好是它的鍵，不多不少；kind 的表剛好是全部的 kind；兩個 README 都連到這一頁。18 個物件、102 個鍵、19 種 kind。
  - **commands.md**（中英）：`fw spec` 那兩段更新。拿掉 1.6d 以後已經不成立的「標 `*` 的還寫不出來」與「之後的步驟才讀」，加上 `derived` 的 manifest、`TODO_` 的 warning，並連到參考頁。
  - **tools.md**（中英）：`fw scaffold` 底下加「以 spec 產生」一節，用 enum 當例子。例子實際跑過。
  - **README**（中英）：參考的表多一列；「建立一個新的 block」那一列也指到 spec。
  - **Claude skill**（`tools/templates/claude_skill.md`，`fw new` 與 `fw skill --update` 寫進專案）：
    - 新建 block、params、hardware、type、enum、msg 時先寫 spec，用 `fw spec check --json` 依 JSON pointer 修正，再 `fw scaffold --spec -`；
    - warning 表示那裡會寫出 `TODO_`；
    - 簡單的 block 仍可用旗標；讀檔案裡的註冊用 `fw spec show --json`。
    - description 也加上 `fw spec`。`check_fw_new.py` 確認 skill 提到的頁存在，清單加上 `en/reference/spec.md`。
  - **驗證**：
    - 故意改壞 3 處，`spec_doc` 都失敗：schema 多一個鍵、英文頁少一列、中文頁多一個 schema 沒有的鍵。
    - 第一次跑時，後兩處報出的是第一處的 `latch`：`spec_doc` 只要 0.03 秒，放回的 `spec.cpp` 和改壞時編出的目的檔落在同一秒，而 tar 只保留到秒，ninja 就沒有重新編譯，跑到的是改壞的 fw。驗證資料夾的 `build_fw.sh` 改用 `tar --format=posix`，保留到 ns，再跑一次，三處各自失敗。之前各步的測試都要幾秒以上，不受影響。
    - `docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 184/184（多了 `spec_doc`），editor unit 165，viewer unit 29（第一次就通過）。
- 2026-12-01，1.9 的補正：`fw types` 沒列出的 `.msg` 也給 warning。
  - **起因**：1.9 的報告說「fw types 沒列出、形狀是 `.msg` 的型別 ID，warning 卻說寫成 `TODO_`」，使用者說修一下。動手前查證，發現那個判斷是錯的：那個 warning 只在 fw 真的寫出 `TODO_` 時出現，訊息正確。真正的缺口相反：
    - block 的埠或 type 的欄位用了 `fw types` 沒列出的 `.msg` ID（例如拼錯的 `sensor_msgs/msg/Imuu`）時，check **完全沒有 warning**；
    - fw 照它的 C++ 名稱與 `#include` 寫，建置時才在 include 那裡失敗；
    - msg 自己的欄位從 1.6d 起就會給這個 warning。BE12 說不認得的型別要給 warning，所以補上。
  - **改了什麼**：
    - `scaffold.cpp` 新增 `unlisted_message`：`.msg` 形狀、不在 `fw types` 列出的 ID 裡，而且不是專案自己在 `msg/` 裡的訊息（rosidl 會建置它）。
    - 埠的 warning（`type_warnings`）與 type 欄位的 warning（`scaffold_struct.cpp`）都用它。訊息是「fw types does not list X: it is written as its C++ name, with its #include; the build finds it, or fails」。
    - `.srv` 不在 `fw types` 裡，fw 無從判斷，這次不處理。
    - 只有 spec 會給這個 warning，旗標的輸出不變。
  - **文件**：
    - 參考頁（中英）、commands.md（中英）照實際行為改寫：`TODO_` 的表只列寫出 `TODO_` 的情況，另一段說明不寫 `TODO_` 的兩種 warning；
    - spec §3.3 原本寫「check 給 warning，若且唯若寫出的檔有 `TODO_`」，改成「有 `TODO_` 時一定有 warning」，再列出另外兩種。
  - **驗證**：
    - `fw_spec` 加上四個情況：沒列出的 `.msg` 在埠上、在 type 的欄位上都給 warning；列出的（`sensor_msgs/msg/Imu`）與專案自己在 `msg/` 的不給。
    - 故意改壞 2 處都失敗：永遠不給、自己的 `msg/` 也給。
    - 新舊 fw 對照 103 種旗標用法，0 個不同。
    - `docker/test_all.sh` 全部通過：ctest 184/184，editor unit 165，viewer unit 29（第一次就通過）。
- 2026-12-01，2a 與 2b 完整計畫擬定：
  - 盤點 1.9 完成後的 `fw/tools/fw/` 與 `fw/editor/` 現況，找出 4 項 2a 前置 CLI 缺口（`kind: "service"`、`fw spec check` 的 `--stdin-files` 與 `derived.files` 預覽、`fw scaffold --spec --json`、`fw types --json` 的未建置 `.msg` 與 `services` 清單）與 3 項 2b 技術風險（`check --edit`、不猜改名的明確 `renames`、UTF-8 與 VS Code UTF-16 座標轉換）。
  - 以 GitNexus 與原始碼統計確認影響範圍：`askNewBlock` / `askNewStruct` / `askNewHardware` / `scaffoldArgs` 牽動 `unit.ts` 28 處、`suite` 18 處、`e2e` 5 處，以及中英範例教學 18 頁與 `tours` 腳本。
  - 將 2a 拆為 `2a.1`–`2a.6` 六步、2b 拆為 `2b.1`–`2b.6` 六步（含 Webview 與跨檔路徑安全性驗證計畫），補入 §3、§4，並將 5 點設計細節列於 §5（D1–D5）待使用者確認後動工。
- 2026-12-01，2a.1 完成：CLI 前置準備（`fw_spec` `1.3`）。
  - **設計確認**：使用者逐點確認 D1–D5，已寫入 §1 並同步更新 spec 文件（`1.3`）。
  - **`kind: "service"`（D1）**：
    - `fw_spec` 升 `1.3`，加入 `kind: "service"`（鍵 `name`、`namespace`、`file`、`request`、`response`），於 `types/<snake>.hpp` 寫出帶巢狀 `struct Request` / `struct Response` 與兩筆 `FW_REGISTER_TYPE` 的服務 struct，並依欄位用到的 ROS 套件更新建置檔。
    - `fw spec show` 與 `fw spec list` 將成對的 `<Outer>::Request` 與 `<Outer>::Response` 註冊讀回為單一 `service` 項目（要求 ID 符合 `<pkg>/<Name>_Request` / `_Response`、無 wire/VIEW/trait、本體僅含 Request/Response 成員，BE9），`list` 不設 `built`。
    - `spec_cases.py` 的 `AddSrv` 與 `PingSrv` 改由 `kind: "service"` 生成（`FILES` 清空），`Spelt` 直接呼叫生成的 `proj::AddSrv` 並通過標準答案 1（`fw_spec_build`）與標準答案 2（`fw_spec_show`）；標準答案 3（`rules_pkg`）亦驗證 `rules::Plan` 為可讀的 `service`。
  - **`derived.files`、`--stdin-files` 與 `--json`（D2）**：
    - `fw spec check --json` 新增 `--stdin-files`（stdin 讀 `{"spec": {...}, "files": {...}}`）與 `derived.files: { "<相對路徑>": "<內容>" }` 預覽；`add_build_needs` 支援 dry-run（`write=false`），使預覽與實際寫出的檔案逐位元組一致（含移除已寫入的 `ros_needs` 註解）。
    - `fw scaffold --spec` 新增 `--json`，靜音 prose 並輸出 `{"wrote": [...], "added": [...], "left": [...]}`。
    - `cli.cpp` 新增 `is_under_root` 與 `read_files_map`（正規化並含結尾路徑分隔符檢查），套用於 `spec check`、`spec show`、`spec list`、`types` 的所有 `--stdin-files` 路徑。
  - **`fw types --json` 補齊（D1）**：
    - 新增 `--stdin-files`；補列專案未建置的 `msg/*.msg`（`source: "ros"`、`group: "<own> (not built)"`、`wire` 齊全，位於 `ros_message_types` 之後以免覆蓋已建置項目）；新增 `"services": [...]`（專案 `types/*.hpp` 成對服務 struct 與 `AMENT_PREFIX_PATH` 下 `share/<pkg>/srv/*.srv`）。
  - **文件同步**：更新 `main.cpp` usage、`fw/docs/reference/{spec,commands}.md` 與 `fw/docs/en/reference/{spec,commands}.md`。
  - **驗證**：
    - 4 項故意改壞（破壞 `show_file` service 配對、省略 `derived.files`、略過未建置 `msg/*.msg`、放寬 `is_under_root` 路徑檢查）全數被測試抓到。
    - `compare_scaffold.py` 103 種旗標用法中 98 項非用法輸出逐位元組相同（5 項用法錯誤僅為 `fw types` 新增 `[--stdin-files]` 之預期差異）。
    - `fw/docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 184/184（含 `fw_spec` 677 項嚴格性、`fw_spec_show`、`fw_spec_build`、`fw_spec_complete`、`fw_spec_diff`、`commands_doc`、`spec_doc`、`manifest`、`fw_scaffold`），editor unit 165/165，viewer unit 29/29。
- 2026-12-01，2a.2 完成：`spec_client`、BE11 版本相容檢查與側邊欄 `fw.library` TreeView。
  - **共享協定與 BE11（`shared/spec_protocol.ts`）**：定義 `SPEC_MAJOR=1` / `SPEC_MINOR=3`、全部 20 種 kind 與 4 個庫分類（`blocks`/`types`/`params`/`hardware`）、`checkSpecVersion`（主版本不符停用、次版本較新照常啟用並保留未知選填鍵）、`filterSpecBySchema`（剔除 `derived` 與非本 kind 鍵，保留次版本新選填鍵），以及 2a.3/2a.4 webview 雙向協定型別。
  - **子行程用戶端（`src/spec_client.ts`）**：透過 `runFw`（無 shell、固定參數、stdin JSON）封裝 `fw spec schema`（含快取與 BE11 檢查）、`check`、`list`、`show`、`scaffold --spec - --json`、`types --json`；新增 `isUnderProjectRoot`、`normalizeProjectRel`（嚴格 `<root> + path.sep` 邊界檢查，擋下路徑穿越與前綴繞過）及 `collectUnsavedProjectFiles`（收集未存檔的 `drivers/`、`algorithms/`、`devices/`、`types/`、`params/`、`filesystem/plugins/`、`msg/` 給 `--stdin-files`）。
  - **側邊欄庫（`src/library_model.ts`、`src/library_view.ts`、`package.json`、`extension.ts`、`graph_editor.ts`）**：於 Explorer 註冊原生 TreeView `fw.library`（「fw Library」），合併 `fw spec list` 與 `fw manifest`（去重並只納本套件 block），標記 `(not built)` 與 `(read-only)`，四群組各附行內 `+` 按鈕（`fw.library.add`），點擊項目跳轉至對應原始檔與行號（`fw.library.openItem`），監看原始檔與 `manifestStamp` 變動自動刷新；抽出純 Node 模組 `library_model.ts`（含 `readPackageName` 讀取 `package.xml` `<name>`）供單元測試直接驗證。
  - **驗證**：
    - `tsc --noEmit` 0 錯誤；editor unit 173/173 通過（含新增 `unit_spec.ts` 8 項測試與資料夾分層規則）。
    - 3 項故意改壞（停用 BE11 主版本檢查、弱化 `isUnderProjectRoot` 路徑分隔符邊界、移除 `buildLibraryGroups` 去重）全數被 `unit_spec.js` 抓到。
    - 真實 VS Code 套件測試（`fw-dev-editor:humble` + 真實 `fw`、`test/suite/spec.test.ts`）通過：4 分組列出 `LibAlg`（標示 `(not built)`）、`LibPose`、`LibSrv`、`LibParams`、`LibHw`，點擊跳轉至 `algorithms/LibAlg/LibAlg.cpp` 精確註冊行號。
- 2026-12-01，2a.3 完成：符號編輯器（Symbol Editor `WebviewPanel`）。
  - **共享模型（`shared/spec_model.ts`、`shared/spec_protocol.ts`）**：時間單位解析與格式化（`ns`/`us`/`ms`/`s`/`min`/`h`/`unbounded` ↔ ns）、JSON Schema 控制項推導與 BE11 次版本未知選填鍵偵測（`schemaFieldsFor`、`unknownOptionalSchemaFields`、`kindApplies`）、JSON Pointer 解碼與選取定位（`selectionFromPointer`、`problemsAtPath`）、13 種 block kind 初始規格與切換（`algorithm`/`bt_*` 預設省略 `form` 由 `fw` 自動推導並回報 `forced_by`）、以及完全由 `derived.matrix` 驅動的 Handler Matrix 操作函式（`materializeHandlers`、`toggleHandlerMatrix`，BE6）。
  - **Extension Host（`src/spec_editor.ts`、`src/extension.ts`、`src/graph_editor.ts`、`esbuild.mjs`、`.vscodeignore`）**：
    - `SpecEditorManager` / `SpecEditorSession` 建立獨立 `WebviewPanel`（嚴格 per-render nonce CSP：`default-src 'none'`、`style-src`、`script-src 'nonce-...'`、`object-src 'none'`、`frame-ancestors 'none'`）；將 `dist/spec_editor.js` 與 `dist/spec_editor.css` 加入建置與 `.vscodeignore` 允許清單。
    - 接上 `fw.library` Blocks 的行內 `+` 按鈕；送出 `check`（帶 `AbortController` 取消過期請求與 `--stdin-files`）與 `scaffold` 前一律經 `filterSpecBySchema` 過濾（BE11）；所有開檔路徑經 `isUnderProjectRoot` 驗證；新建後依 BE14 銜接 `offerBuild` / `buildProject` 與 `onBuilt` 回呼。
  - **Webview UI（`webview/spec_editor.tsx`、`webview/spec_widgets.tsx`、`webview/spec_editor.css`）**：
    - 頂端列涵蓋全部 13 種 block kind、名稱、form 切換與 `forced_by` 鎖定標記、致動者標記、目標路徑、`Create` / `Create & Build`（error 停用、BE12 warning 放行）。
    - KiCad 式符號框：左側 `inputs`（內嵌 JSX `<svg>` 依 `trigger`/`latest`/`sync`/`inout` 區分 pin 圖示）、右側 `outputs`（標示 `device`/`stream`/`guaranteed`）、上下移序與刪增、下方外圍 `resources`/`calls`/`serves`。
    - Class **Handler 矩陣**完全由 `derived.matrix` 決定每格可勾項目（`TRIG`/`U`/`?`/`E`）並即時顯示 `derived.signatures`；右側屬性面板動態讀自 `fw spec schema`（含 `x-fw-clause`、`{cpp}` 標註「建置時才檢查」BE12 與次版本未知欄位回退編輯 BE11）；底部 Problems / Live Preview / Build 抽屜全採 React JSX 自動跳脫，零 `dangerouslySetInnerHTML` 與不安全 DOM sink。
  - **驗證**：
    - `tsc --noEmit` 0 錯誤；editor unit 179/179 通過（含 `unit_spec.ts` 新增 6 項測試與 Webview 靜態安全掃描、資料夾分層規則）。
    - 3 項故意改壞（放寬 `parseDurationText` `unbounded` 檢查、破壞 `toggleHandlerMatrix` `optional` 切換、破壞 `selectionFromPointer` `handlers` 對應）全數被 `unit_spec.js` 抓到。
    - 真實 VS Code 套件測試（`fw-dev-editor:humble` + 真實 `fw`、`test/suite/spec.test.ts`）4/4 通過（2s）：0 CSP 違規（含負向 `breakPolicy` 驗證 CSP 監視生效）、即時預覽與寫出 `GainFilter.cpp` 逐位元組一致、`MotorAct` 致動者被迫 class + 矩陣取消 `USES("in1")` 即時更新預覽並寫檔、`ros_service_in`/`fs_plugin` 切換與 BE12 error 停用 / warning 放行驗證。
- 2026-12-01，2a.4 完成：型別編輯器（7 種非 block kind）與符號編輯器 pin 內嵌「New type…」子視圖。
  - **共享模型與工具（`shared/spec_model.ts`、`shared/spec_protocol.ts`、`src/params_template.ts`）**：
    - 新增 `TYPE_EDITOR_KINDS`、`FIELD_SCALAR_TYPES`、`MSG_SCALAR_TYPES`、`FW_UNITS`、`snakeCase`、`parseFieldValueInput`/`formatFieldValueInput`（支援 JSON 陣列預設值／初始值 `fw_spec 1.2`）、`hardwareFieldFromRobotEntry`（支援將 `robot.yaml` 標量與數字 list 如 `[0.0, 0.0, 1.57]` 轉為 `float64[]` + `unit`）、`createdTypeRef`（依種類計算回填至 pin 的 `{id}` 或服務的 `{cpp}`）。
    - `switchSpecKind` 切換型別種類時自動清理各種類不相容的欄位鍵（`sanitizeFieldsForKind`）。
    - `params_template.ts` 新增純函式 `paramsConfigYamlFromSpec`，依新建的 `params` spec 透過 `paramsFileText` 產生 `config/<snake>.yaml`（D2）。
  - **Extension Host（`src/spec_editor.ts`、`src/extension.ts`）**：
    - 接通側邊欄 `fw.library` 全部四組（`Blocks`/`Types`/`Parameters`/`Hardware`）的行內 `+` 按鈕至 `SpecEditorManager.openForLibraryGroup`。
    - 處理 `createParamsYaml`（經 `isUnderProjectRoot` 邊界驗證後以 `wx` 寫出 `config/<snake>.yaml` 並於側欄開啟）及子視圖建立完成時先刷新 `fw types` 再通知回填。
  - **Webview UI（`webview/spec_type_view.tsx`、`webview/spec_widgets.tsx`、`webview/spec_editor.tsx`、`webview/spec_editor.css`）**：
    - `FieldTypeEditor`（支援基本型別、多維 `T[]`/`T[N]`、專案與 ROS 型別 ID、`{id, cpp}` 切換、`.msg` rosidl 語法）、`FieldValueEditor`（標量、JSON 陣列與 `{cpp}` 標註 BE12）、`UnitSelect`。
    - `TypeEditorStage` 涵蓋全部 7 種非 block kind：`params`（欄位表 + 群組表 + 建後一鍵產生 `config/<snake>.yaml`）、`hardware`（`robot.yaml` 一鍵帶入列，含數字 list）、`type`（`wire` + `adapter`、`view`、`cow`、`tile`、`store`）、`enum`（值清單）、`msg`（常數表 + 欄位表）、`service`（`Request` / `Response` 雙欄位表）、`file_validator`（函式名與衍生簽章）。
    - 符號編輯器所有 pin / resource / call / serve / `params` / `srv` 的型別選單提供 `+ New type…` / `+ New service…`，點擊於同一面板推入內嵌型別編輯器子視圖（D3），按下 `Create & Use` 建檔、刷新 `fw types` 後自動回填該 pin 並立即更新符號編輯器即時預覽。
  - **驗證**：
    - `tsc --noEmit` 0 錯誤；editor unit 182/182 通過（含 `unit_spec.ts` 17 項測試與 3 個 webview 檔靜態安全掃描）。
    - 3 項故意改壞（破壞 `hardwareFieldFromRobotEntry` 數字 list 推導、破壞 `createdTypeRef` service `{cpp}` 格式、弱化 `paramsConfigYamlFromSpec` 檔名驗證）全數被 `unit_spec.js` 抓到。
    - 真實 VS Code 套件測試（`fw-dev-editor:humble` + 真實 `fw`、`test/suite/spec.test.ts`）6/6 通過（5s）：7 種非 block kind 實際建檔 + `config/filter_params.yaml` 寫出 + `robot.yaml` 數字 list 匯入，以及符號編輯器 pin 內嵌子視圖新建 `NavPose` 後自動回填並即時更新 `#include "types/nav_pose.hpp"` 預覽，0 CSP 違規。
- 2026-12-01，2a.5 完成：BE15 所有建立入口遷移至符號／型別編輯器，並移除舊問答精靈。
  - **預填規格與共用流程（`src/block_ports.ts`、`src/spec_editor.ts`）**：
    - `block_ports.ts` 以 `scaffoldSpec(graph, block)` 取代 `scaffoldArgs`，直接輸出 `fw_spec 1.3`（帶已知型別的 `inputs`/`outputs`/`resources`、algorithm 接至 device 的 `device: true` 與 driver `params` 對應）。
    - `spec_editor.ts` 新增 `viewColumn`（從畫布開啟時以 `besideColumn()` 開在側欄，保持畫布可見且即時呈現新建方塊）、可覆寫的 `openFile`、`firstEnv` 與 `onError` 回呼，建檔後自動開啟主檔案並依 BE14 銜接建置與回呼。
  - **BE15 入口遷移（`src/graph_editor.ts`、`src/tree_editor.ts`）**：
    - Graph 畫布 `New block` 保留 `tree` 與 `from the world (sim only)` 於畫布；C++ block 開啟符號編輯器（建置完成後依 BE14 自動置入畫布）；`parameters`/`type`/`hardware` 開啟型別編輯器（`hardware` 帶入 `robot.yaml` 項目含數字 list）。
    - Graph 畫布 `Create this block's source file`（`fw.scaffoldBlock`）以 `scaffoldSpec` 預填開啟符號編輯器；`Write a TypeAdapter…` 依 D4 保留原行為至 2b.3 統一遷移。
    - Tree 畫布 `New block` 保留 `pickLeafKind()` 選擇 `bt_action`/`bt_stateful`/`bt_condition` 後開啟符號編輯器，建置完成後更新 palette 並通知拖曳。
  - **移除舊問答精靈（`src/new_block.ts`）**：
    - 刪除 `askNewBlock`、`askNewStruct`、`askNewHardware`、`scaffoldArgsOf` 及相關問答輔助函式（397 行縮減至 83 行，僅留 `tree_header.ts`/畫布共用的型別、單位、期間與建置輔助函式）；同步移除 `graph_editor.ts` 舊 `offerBuild`/`scaffold` 私有方法。
  - **測試遷移與驗證**：
    - `test/unit.ts` 遷移 `scaffoldSpec` 測試（含 `device: true` 與 driver `params`）並同步比對 `FW_UNITS` 與 `src/units.cpp`；`test/suite/editor.test.ts` 與 `test/suite/tree.test.ts` 全面遷移至以 probe 驅動符號／型別編輯器；`test/e2e/e2e.test.ts` 遷移 `hardware`（含 `robot.yaml` 數字 list）並新增涵蓋全部 BE15 入口與 `writeAdapter`（D4）的真實 VS Code e2e 測試。
    - 3 項故意改壞（停用 `scaffoldSpec` 的 `writesDevice`、停用 driver `params` 映射、自 `FW_UNITS` 移除 `"Hz"`）全數被 `unit.js` 抓到（並在第二項順勢補上 driver `params` 單元測試）。
    - `fw/docker/test_all.sh` 全部通過：`-Werror` 建置乾淨，ctest 184/184，editor unit 176/176，viewer unit 29/29。
    - `fw/docker/test_editor.sh --all` 全部通過：editor `--e2e` 16/16（54s）、viewer `--e2e --vsix` 1/1（4s）、viewer suite 8/8（5s）、editor suite 98/98（3m），0 CSP 違規。

- 2026-12-02，2b.1 完成：`fw spec check --edit`、`fw spec apply` 骨架、局部範圍紀錄、BE7 第 2/3 級判定與標準答案 4。
  - **局部範圍紀錄（`fw/tools/fw/spec.hpp`、`fw/tools/fw/spec_show.cpp`）**：
    - `Arg` 與 `Found` 補齊結尾 byte offset；`Shown` 新增 `view`、`reg_span`、`second_reg_span`、`clauses`（依原始碼順序記錄每個子句與參數起訖 byte 範圍）與 `spans`（JSON pointer 對應精確範圍）。
  - **編輯模式與 `fw spec check --edit`（`fw/tools/fw/scaffold.cpp`、`fw/tools/fw/scaffold_struct.cpp`、`fw/tools/fw/spec.cpp`）**：
    - `BlockRequest` / `StructRequest` 新增 `edit_mode` 與 `edit_file`：允許既有檔案、一檔多註冊（如 `algorithms/io/nav_ros.cpp#nav_ros_out`）與既有 `namespace`/`id`/`view_fn`。
    - `fw spec check --json [--stdin-files] --edit <file>[#<name>] [--rename <old>=<new>]...` 回報 BE7 `level`（`auto` / `listed` / `refused`）與 `todo`。
  - **`fw spec apply` 骨架、BE7 判定與 Oracle 4（`fw/tools/fw/spec_apply.cpp`）**：
    - 實作 `fw spec apply <file>[#<name>] [--json] [--stdin-files] [--edits] [--rename <old>=<new>]... [--root <project>]`，嚴格驗證所有目標與輸出路徑位於 `<projectRoot>` 下（`is_under_root`）。
    - BE7 第 3 級拒絕：`kind` 變更、block/type `name` 變更、type `id` 變更、block `function`↔`class` 互換均回傳 `level: "refused"`、0 edits、非零結束碼。
    - BE7 第 2 級分類：刪埠與 class block `trigger`↔`latest` 互換回報 `level: "listed"` 與 `todo`。
    - Oracle 4 語意無變動判定：無改名且正規化 spec 語意相同時回傳 `level: "auto"`、0 edits、0 creates，直接寫檔模式下檔案逐位元組不變。
  - **驗證（新 ctest `fw_spec_apply`：`fw/tests/check_fw_spec_apply.py`）**：
    - Oracle 4 涵蓋全部 171 個可讀註冊（`ekf_nav=49`、`rules_pkg=17`、`sample_ros_pkg=31`、`spec_cases.py=74`）全數 0 edits，含繁體中文註解之檔案直接套用逐位元組不變。
    - 涵蓋 BE7 第 3 級拒絕、第 2 級分類、一檔多註冊 `#<name>` 消歧、`--stdin-files` 與目錄穿越拒絕；刻意停用 `form` 切換拒絕的 mutation 測試被 `fw_spec_apply` 立即抓到。
    - `fw_spec`、`fw_spec_complete`、`fw_spec_apply` 與 editor/viewer unit tests 全數通過。

- 2026-12-02，2b.2 完成：BE7 第 1、2 級 block 局部改寫（子句與埠 tuple 局部替換、標準順序插入、唯一 handler 簽名更新、新 handler 空殼、`#include` 與建置檔 `TextEdit`）。
  - **建置檔修改組計算（`fw/tools/fw/cli.hpp`、`fw/tools/fw/scaffold_build.cpp`）**：
    - 新增 `plan_build_needs()` 與 `BuildFileChange`，不更動既有 `add_build_needs()` 介面，支援從 `--stdin-files` 讀取未存檔之 `CMakeLists.txt` / `package.xml` 並回傳變更前後內容，再以最小前綴／後綴 diff 產生 1-based `{line, col}` `TextEdit`。
  - **Block 局部改寫引擎（`fw/tools/fw/spec_apply.cpp`）**：
    - **註冊巨集局部替換**：`INPUTS`/`OUTPUTS`/`RESOURCES` 以單一埠 tuple 粒度局部增刪改（未變動埠保留原檔位元組，含 `using` 別名與時間寫法）；連續刪除多個 tuple 確保零重疊範圍。handler 子句與標量子句（`PARAMS`/`PREFIX`/`ONE_INSTANCE`/`PERIOD`/`OPTIONS`/`WATCHDOG`/`SERVICE`/`ON_ERROR`）僅替換變動子句；新子句依「同類子句最後一個之後 → 標準子句順序」插入，保留如 `Ekf` 之自訂子句順序。
    - **Handler 簽名與空殼（BE7）**：實作 C++ 類別與自由函式宣告掃描器，僅在恰好找到唯一宣告且參數個數與舊註冊一致時才更新參數列表（並保留未變動參數之既有寫法與參數名，如 `fw::Msg<T> m`、`const EkfParams& p`），否則降級 `level: "listed"` 並於 `todo` 列出應有簽名與行號（overload 不誤改）；新增 handler 自動在 `private:`/`protected:` 前（確保 `public` 可見）或 `};` 前插入帶 `// TODO:` 空殼；刪除埠／handler 永遠保留 method 本體。
    - **自動補 `#include` 與建置檔**：比對新介面所需標頭（含 `<chrono>` 與新 ROS 訊息標頭）插入既有 `#include` 區尾端，並同步輸出 `CMakeLists.txt` 與 `package.xml` 之 `TextEdit`。
  - **驗證（`fw/tests/check_fw_spec_apply.py`、`fw/CMakeLists.txt`）**：
    - 涵蓋 `Ekf` 自訂子句順序與別名保留＋改後 Oracle 4 驗證、`ScaleFn`（function block＋中文註解＋新增 ROS `sensor_msgs/msg/Imu` 補 `#include`/`CMakeLists.txt`/`package.xml`）、`GainCls`（新增 `trigger` 與 `ON_PERIOD` 補 `<chrono>` 與空殼）、`Overloaded`（overload 不誤改）、`SwapAlg`（`latest`↔`trigger` 互換與刪埠保留本體），所有修改後檔案均以真實 `g++ -std=c++17 -fsyntax-only` 編譯通過。
    - 刻意弱化 overload 唯一性檢查的 mutation 測試（`matches.size() >= 1`）立即被 `fw_spec_apply` 抓到 3 處錯誤；還原後 `fw_spec`、`fw_spec_complete`、`fw_spec_apply` 3/3 通過。

- 2026-12-02，2b.3 完成：BE9 型別局部修改、BE5 原子 `WorkspaceEdit` 修改組統一，以及畫布 `Write a TypeAdapter…` 遷移。
  - **C++ 型別局部改寫與建置修改組（`fw/tools/fw/spec_apply.cpp`、`scaffold_build.cpp`、`scaffold.cpp`、`spec.cpp`、`spec.hpp`、`cli.hpp`）**：
    - `scaffold_build.cpp` 新增 `plan_message_build()`（保留既有 HIGH 風險 `add_message_build()` 不變），支援對未存檔 `CMakeLists.txt` / `package.xml` 計算 `.msg` 建置差異；`fw scaffold --spec -` 支援 `--edits --stdin-files`，改以 `EditPlan` 回傳新建檔與建置檔修改組而不直接寫磁碟（BE5 D6 統一）。
    - `spec_apply.cpp` 完整實作 7 種非 block 型別之局部改寫（未變動成員與中文註解逐行保留、相鄰 `RawEdit` 合併以相容 VS Code `WorkspaceEdit`）：
      - `params`（`FW_PARAMS`）：同步更新 struct 成員初始值與 `DEFAULT(...)`、`RANGE`/`UNIT`/`DESC`/`KEY`/`GROUP`（`PERSIST`/`APPLY`）；依 BE9 於 `classify_edit` 與 `spec check --edit` 即時比對成員初始值與 `DEFAULT(...)`，兩處原本不一致時拒絕修改該預設值（但允許改同一欄位的其他屬性）。
      - `hardware`（`FW_HARDWARE`）：更新成員與 `FIELD`/`UNIT`/`DESC`/`KEY`。
      - `type`（`FW_REGISTER_TYPE`）：同步更新 `FW_COW_TYPE` 與 `FW_TILE_TYPE` / `FW_TILE_UNCHECKED` 成員清單；新增 `view` 或 `store` 自動在命名空間內補宣告並產生／附加 `types/<snake>.cpp` 空殼；既有型別新增 `wire` + `adapter: true` 自動產生 `types/<snake>_ros.hpp`、於 `FW_REGISTER_TYPE` 前補 `#include`、更新第 3 參數並計算 `CMakeLists.txt` / `package.xml` 修改組；移除 `view` 或 `store` 保留 `.cpp` 本體並以 `level: "listed"` 列出 `todo`（BE7）。
      - `enum`（`FW_ENUM`）、`msg`（`.msg` 保留 `#` 註解並更新 `rosidl_generate_interfaces` / `package.xml`）、`service`（巢狀 `Request`/`Response` 同步改寫與補標頭）、`file_validator`（更新巨集與補新函式空殼，保留舊函式本體）。
  - **編輯器 BE5 原子 `WorkspaceEdit` 與入口遷移（`fw/editor/shared/spec_protocol.ts`、`src/spec_client.ts`、`src/spec_edits_pure.ts`、`src/spec_workspace_edit.ts`、`src/spec_editor.ts`、`src/graph_editor.ts`）**：
    - 新增純函式模組 `spec_edits_pure.ts` 與 VS Code 套用器 `spec_workspace_edit.ts`：實作 D5 的 1-based UTF-8 byte 欄號 → 0-based UTF-16 `Position` 換算（支援繁體中文與 4-byte emoji）、所有 `edits`/`creates` 嚴格 `<projectRoot> + path.sep` 路徑檢查、以及 BE5 的 `TextDocument.version` 漂移檢查與單一原子 `vscode.WorkspaceEdit` 套用（單步 Undo 跨檔還原）。
    - `SpecEditorSession.runCreate` 全面改走 `fw scaffold --spec - --edits --json --stdin-files` + `applySpecPlan`（並在建檔後呼叫 `specClient.invalidateTypes()` 清除舊型別快取）；畫布 `GraphSession.writeAdapter` 改走 `fw spec show` → `fw spec apply --edits --json --stdin-files` → `applySpecPlan`（非 BE9 手寫 struct 仍安全回退至 `fw scaffold --kind adapter`）。
    - 同步為 `SearchableSelect` 選項補上 `data-value` 屬性並更新 `editor.test.ts` 查詢。
  - **驗證**：
    - `fw_spec_apply` 擴充 10 組 2b.3 測試（涵蓋 7 種型別、雙處預設值不一致拒絕、`FW_COW_TYPE`/`FW_TILE_TYPE` 同步、`wire`+`adapter`、`scaffold --edits` 與 `g++ -std=c++17 -fsyntax-only` 編譯）；弱化 BE9 雙處預設值保護的 mutation 測試立即抓出 4 處失敗；還原後 `fw_spec`、`fw_spec_complete`、`fw_spec_apply` 3/3 通過。
    - `tsc --noEmit` 0 錯誤；editor unit 183/183 通過（含 D5 CJK/emoji 欄號換算、BE5 版本比對與路徑越界測試）。
    - 真實 VS Code 驗證全數通過：editor `--e2e` 16/16（含改走 `fw spec apply` 的 `writeAdapter`）、viewer `--e2e` 1/1、viewer suite 8/8、editor suite 96 passing / 0 failing（含 `BE5 atomic WorkspaceEdit` 含繁體中文註解之跨檔套用、版本檢查與單步 Undo）。

- 2026-12-02，2b.4 完成：BE8 跨檔埠名與欄位名修改（精確範圍替換、記憶體重解析等價驗證、壞檔拒絕、`hardware` 隱式對應補寫、以及編輯器 `*.graph.layout.json` 同步）。
  - **跨檔改名引擎（新增 `fw/tools/fw/spec_rename.cpp`，連結至 `fw/CMakeLists.txt` 與 `fw/tools/fw/spec.hpp`）**：
    - 嚴格驗證顯式 `renames`（不猜改名，檢查來源存在、目標存在、同類埠匹配與無重複），記錄 `port_renames`/`field_renames` 及每個圖檔符合型別的實例清單 `rename_instances`（與 `fs_plugin` 的 `rename_prefix`），透過 `apply_plan_json` 回傳給編輯器。
    - **埠改名**：掃描專案全部 `*.graph.yaml` 與 `*.tree.yaml`（支援 `--stdin-files` 未存檔內容，嚴格驗證 `is_under_root`），共用 `fw::parse_graph_text` 與 `fw::parse_tree_file` 解析——只要任一圖檔或樹檔解析失敗即拒絕改名並指出檔名與錯誤。僅對符合 block 型別的實例（或符合 `fs_plugin` prefix 之 URI、符合 BT leaf 型別之樹節點）以精確 YAML byte 範圍替換連線三種寫法（含 `scheme://path[#frag]:port`）、`taps[].output`、6 種以埠為鍵之設定（`queue`、`max_wait`、`input_timeout`、`watchdog`、`sim`、`topics`）與樹節點埠鍵；修改後在記憶體重解析並逐欄比對結構等價，不符即拒絕；列出錄製檔（`/fw/tap/...`）、viewer 面板、專案外套件於 `unmodified_notes`（CLI 直寫模式另說明不改 `*.graph.layout.json`）。
    - **欄位改名**：
      - `params`（`FW_PARAMS`）：跳過帶 `KEY("...")` 覆寫之欄位；透過 `list_project` 找出所有使用該參數型別的 block，從專案圖檔收集 `config://<path>[#/<scope>]` 連線（含 JSON Pointer `#/scope`），檢查鍵衝突、精確替換目標 YAML 鍵，並以 `fw::parse_param_yaml` + `fw::param_canonical` 重解析驗證等價。
      - `hardware`（`FW_HARDWARE`）：找出使用該硬體型別的 block 實例，更新既有 `hardware:` 鍵，並對原本靠同名對應未寫出的欄位自動補入 `hardware: { 新名: 舊名 }`（支援 flow 與 block map 縮排），並以 `fw::parse_graph_text` 重解析驗證等價。
      - `type` / `msg` / `service`：同步更新成員與 `FW_COW_TYPE`/`FW_TILE_TYPE`，並於 `unmodified_notes` 說明既有 `data://` 檔或外部 C++ 參照不自動遷移。
  - **目標原始碼局部改名（`fw/tools/fw/spec_apply.cpp`）**：
    - `plan_block_edits` 針對純埠改名僅局部替換 `INPUTS`/`OUTPUTS`/`RESOURCES`/`WATCHDOG` 及 handler 子句（含 `ON`/`ON_SYNC`/`ON_EMERGENCY`/`SAFE_STOP`/`CALLS`/`SERVES` 的 `USES`/`EMITS`，並跳過 `INIT(...)` 內字串）中的埠字串，透過 `rename_slots` 確保純埠改名完全不動 C++ 參數名與方法本體（BE8）。
    - `patch_struct_body` 記錄成員識別字精確範圍 `name_start`/`name_end`，純欄位改名僅替換識別字保留型別拼法與中文註解；支援 `.msg` 與 `service`（`Request`/`Response`）欄位改名。
  - **編輯器 `*.graph.layout.json` 同步（`fw/editor/shared/spec_protocol.ts`、`src/spec_client.ts`、`src/spec_edits_pure.ts`、`src/spec_workspace_edit.ts`）**：
    - `spec_edits_pure.ts` 新增純函式 `renameLayoutText()`，依 `fw` 回傳之 `renames.instances` / `renames.prefix` 僅更新符合實例與 prefix 的 `edges` 路由鍵與 group `exposed` pins（同名不同實例不動）。
    - `applySpecPlan` 將受影響的 `*.graph.layout.json` 納入同一筆原子 `vscode.WorkspaceEdit` 套用。
  - **驗證**：
    - 新 ctest `fw_spec_rename`（`fw/tests/check_fw_spec_rename.py`）涵蓋 3 種連線寫法、`scheme://...:port`、`ros_output` `topics`、BT leaf `*.tree.yaml`、同名不同 block 隔離、壞圖檔與壞樹檔拒絕、`params` `#/scope` + `KEY` + 鍵衝突、`hardware` 顯式更新＋隱式 `{ 新名: 舊名 }` 補寫、`type` `FW_COW_TYPE` 與同時交換（`a↔b`）、繁體中文註解保留及 `g++ -std=c++17 -fsyntax-only` 編譯檢查；弱化壞圖檔拒絕保護的 mutation 測試立即抓到 6 處失敗；還原後 `fw_spec`、`fw_spec_complete`、`fw_spec_apply`、`fw_spec_rename` 4/4 通過。
    - `tsc --noEmit` 0 錯誤；editor unit 184/184 通過（含 `renameLayoutText` 與 `parseApplyOutput` 測試）；真實 VS Code 驗證：editor `--e2e` 16/16、viewer `--e2e` 1/1、viewer suite 8/8、editor suite 100/100＋新增 `BE8 port rename via applySpecPlan` 原子更新 `.cpp` + `*.graph.yaml` + `*.graph.layout.json` 通過。

- 2026-12-02，2b.5 完成：編輯器修改介面與入口（畫布右鍵 `Edit block…`、原始碼 CodeLens、庫 TreeView 點擊開啟）、讀不懂／外部套件唯讀顯示、`where` 跳原始碼、外部改檔自動同步、以及套用前跨檔 Diff 與 BE7 第 2／3 級提示。
  - **修改模式純邏輯與跨檔 Diff（新增 `fw/editor/shared/spec_edit_model.ts`、`fw/editor/shared/spec_model.ts`、`fw/editor/shared/spec_protocol.ts`）**：
    - 顯式改名追蹤（`stampOriginalNames`、`computeExplicitRenames`、`syncHandlersOnPortRename`、`stripOriginKeys`）：每個載入的既有埠／欄位保留 `__fwOrigin`，只在該列改名時產生 `renames`（不猜改名，BE8），送出 spec 前自動剝除內部鍵。
    - 新增 `manifestBlockToSpec()`，供外部／內建套件或無法由 `fw spec show` 讀取的 block 以 manifest 結構呈現唯讀符號畫面。
    - 新增 `findRegistrationMacros()`，掃描 C++ `FW_REGISTER_*`、`FW_PARAMS`、`FW_HARDWARE`、`FW_ENUM`（略過註解、`#define`、字串，並將成對 `::Request`+`::Response` 合併為單一 service 鏡頭）。
    - 新增 `applyTextEditsInMemory()`（UTF-8 byte 欄號換算）與 `computeUnifiedDiffLines()` / `buildEditPlanDiffs()`，以純文字行結構產生跨檔 unified diff 供 React JSX 安全渲染（0 不安全 DOM sink）。
  - **三種入口與原始碼 CodeLens（新增 `fw/editor/src/spec_codelens.ts`，更新 `package.json`、`extension.ts`、`library_view.ts`、`graph_editor.ts`、`webview/graph/nodes.tsx`）**：
    - 原始碼 CodeLens：於 ROS 套件內 C++/C 與 `msg/*.msg` 的註冊巨集上方提供 `Edit in Block Editor`（觸發 `fw.openSpecEditor`）。
    - 畫布右鍵 `Edit block…`（`fw.editBlock`，於 `nodes.tsx` 輸出 `editable` 情境旗標，排除缺檔／tree 節點）：專案 block 直接開啟修改模式（含未建置時退回 `fw spec list`），外部／內建套件 block 以 manifest 唯讀開啟。
    - 庫 TreeView（`fw.library`）：點擊條目改由 `SpecEditorManager.openForLibraryEntry` 開啟編輯器（專案可編輯、外部唯讀），並新增行內按鈕 `fw.library.openSource` 保留直接跳原始碼能力。
  - **修改模式 Session 與 Webview UI（`fw/editor/src/spec_editor.ts`、`webview/spec_editor.tsx`、`webview/spec_property_panel.tsx`、`webview/spec_editor.css`）**：
    - `SpecEditorSession` 支援載入 `fw spec show`、讀不懂時附 `why` 並回退唯讀（block 以 manifest 顯示）、監聽原檔外部修改（未修改自動重跑 `show` 重載、已修改顯示 `external-change-banner` 與 `Reload from source` 按鈕）、即時 `fw spec check --edit`（BE6，不寫死規則）並顯示 BE7 第 3 級紅橫幅（停用 Apply）與第 2 級黃橫幅（含可點擊 `todo` 跳轉行號）。
    - 屬性面板依 `where` 提供 `Line L ↗` 跳原始碼按鈕；底部新增跨檔 `Diff` 分頁（含 `renames` 摘要、包含 `*.graph.layout.json` 的全部修改預覽與 `unmodified_notes`）；套用走 BE5 原子 `applySpecPlan`（支援 `Apply` 與 `Apply & Build`）。
  - **驗證**：
    - 新增 3 組單元測試（`fw/editor/test/unit_spec.ts`）涵蓋顯式改名追蹤與 handler 同步、CodeLens 巨集掃描、manifest 唯讀轉換與 UTF-8 跨檔 Diff；刻意停用 `computeExplicitRenames` 的 mutation 測試立即被 `unit_spec.js` 抓到；還原後 `tsc --noEmit` 0 錯誤，editor unit 187/187 通過。
    - 真實 VS Code 套件新增 3 組 2b.5 測試並更新 `fw.library.openItem` 與 `editor.test.ts` context 測試：全套 `test_editor.sh --all`（editor `--e2e` 16/16、viewer `--e2e` 1/1、viewer suite 8/8、editor suite 104/104）與 0 CSP 違規全部通過。

- 2026-12-03，2b.6 完成：真實 VS Code 2b 端對端驗證、跨檔改名開啟畫布時之 `*.graph.layout.json` 存檔競態修正，以及 2b CLI 旗標與中英文 `commands.md` 同步。
  - **真實 VS Code 2b 端對端測試（`fw/editor/test/e2e/e2e.test.ts`）**：
    - 建立隔離之真實 ROS 2 套件（`e2e_edit_pkg`，安裝 `fw` 並實際執行 `colcon build` 與 `fw check`），以畫布右鍵 `Edit block…`（`fw.editBlock`）開啟已建置 block `Filter`，連續驗證四項情境：
      1. **修改既有 block 並實際重編（BE7 第 1 級）**：新增 `latest` 輸入 `scale` 並於 Handler 矩陣勾選 `on_raw` 的 `USES` → `Apply & Build` 局部更新 `Filter.cpp`（自動更新 `on_raw` 簽名並保留既有方法本體與繁體中文註解）、實際執行 `colcon build` 重建 `.so` 與 manifest、活畫布自動出現 `filt.scale` 且 `fw check` 通過。
      2. **跨檔埠改名與重編（BE8）**：將 `raw` 改名為 `sample`，`Diff` 分頁預覽跨 3 檔變更（`Filter.cpp`、`graphs/main.graph.yaml`、`graphs/main.graph.layout.json`）→ `Apply & Build` 原子更新 3 檔並重編，畫布以 `filt.sample` 取代 `filt.raw`、`queue` 鍵與 layout 路由鍵同步更新、`fw check` 通過。
      3. **BE7 第 2 級提醒（`listed`）**：刪除 `bias` 輸入（同步驗證 `pruneHandlersOnPortRemove` 清理 `USES`）→ 顯示黃橫幅與 `todo` 跳轉至 `Filter.cpp`；套用後移除註冊埠但完整保留 `on_raw` 本體與中文註解。
      4. **BE7 第 3 級拒絕（`refused`）**：將 `class` 切為 `function` → 顯示紅橫幅、`Apply` 與 `Apply & Build` 皆停用、`Filter.cpp` 逐位元組未動、0 CSP 違規。
  - **端對端測試揭露並修正之真實問題**：
    - **開啟畫布下 BE8 改名之 layout 存檔競態（`fw/editor/src/spec_workspace_edit.ts`、`fw/editor/src/canvas_session.ts`）**：先前 `applySpecPlan` 先存 `*.graph.yaml` 再存 `*.graph.layout.json`，導致開啟中的 `CanvasSession` 於 `onDidSaveTextDocument(graph)` 觸發 `pruneLayout()` 覆寫磁碟上的 layout 並引發 VS Code `File Modified Since` 錯誤。改為先存 `*.graph.layout.json` 再存 `*.graph.yaml`，並於 `CanvasSession` 監聽 companion layout 存檔事件立即同步 `layoutChangedOutside()`。
    - **2b CLI 文件與用法同步（`fw/tools/fw/main.cpp`、`fw/docs/reference/commands.md`、`fw/docs/en/reference/commands.md`）**：補齊 `fw scaffold --spec` 之 `--edits` / `--stdin-files`、`fw spec check` 之 `--edit` / `--rename` 及 `fw spec apply` 子命令，使 `commands_doc` 100% 通過。
  - **驗證**：
    - `pruneHandlersOnPortRemove` 故意改壞 mutation 測試立即被 `unit_spec.js` 抓到；`spec_workspace_edit.ts` 存檔順序競態亦已由 2b.6 e2e 實測驗證。
    - `fw/docker/test_all.sh` 全數通過：`-Werror` 建置乾淨，ctest **186/186**（含 `commands_doc`、`spec_doc`、`fw_spec_apply`、`fw_spec_rename`），editor typecheck 0 錯誤＋unit **187/187**，viewer typecheck 0 錯誤＋unit **29/29**。
    - `fw/docker/test_editor.sh --all` 全數通過：editor `--e2e` **17/17**（1m，含 2b.6 12s）、viewer `--e2e --vsix` **1/1**（4s）、viewer suite **8/8**（5s）、editor suite **104/104**（3m），0 CSP 違規。

- 2026-12-03，第三階段總驗證完成（2a.6 依使用者決定留待使用者自行重寫教學）：
  - **全套自動化測試與模擬煙霧測試**：
    - `fw/docker/test_all.sh`：`-Werror` 編譯乾淨，CTest **186/186** 通過（含 `fw_spec`、`fw_spec_show`、`fw_spec_complete`、`fw_spec_build`、`fw_spec_diff`、`fw_spec_apply`、`fw_spec_rename`、`commands_doc`、`spec_doc`），editor typecheck 0 錯誤＋unit **187/187**，viewer typecheck 0 錯誤＋unit **29/29**。
    - `fw/docker/test_editor.sh --all`（真實 VS Code）：editor `--e2e` **17/17**、viewer `--e2e --vsix` **1/1**、viewer suite **8/8**、editor suite **104/104**，0 CSP 違規。
    - `fw/docker/isaac_smoke.sh s3 / s5 / s6 / s7 --mock`：4/4 全數 `ok`（含 `s7` 兩輪 6001 步 lockstep 完全一致）。
  - **基底映像重建與驗收**：
    - `fw/docker/build_base.sh amd64`：成功重建 `fw-humble:0.1.0`、`fw-editor.vsix` 與 `fw-viewer.vsix`，並通過 `.vscodeignore` 完整資產檢查（含 `spec_editor.js` / `spec_editor.css`）。
    - `fw/docker/accept_base.sh fw-humble:0.1.0`：`ACCEPTED`（`fw new`、專案 thin Dockerfile、`.vsix` 存在、`colcon build`、`fw check`、`fw launch` 服務與 job 全數通過）。
  - **安全性核對**：
    - `fw/editor/webview/` 0 處 `dangerouslySetInnerHTML`/`innerHTML`/`outerHTML`/`document.write`/`insertAdjacentHTML`/`alert`/`confirm`/`prompt`；`spec_editor` 使用每渲染隨機密碼學 `nonce` 嚴格 CSP，0 CSP 違規；0 新增外部 npm 相依；所有檔案讀寫與子行程路徑均受 `isUnderProjectRoot` / `is_under_root` 保護。
  - **BE1–BE15 逐條核對**：
    - **BE1（C++ 只由 fw 讀寫）**：**完成**（所有 spec 讀取、檢查、產生、局部改寫均由 `fw` 執行；`spec_codelens.ts` / `findRegistrationMacros` 僅定位巨集行號以顯示 CodeLens，不解讀子句與語意）。
    - **BE2（spec 形式與嚴格檢查）**：**完成**（`fw_spec` 1.3，涵蓋全部 13 種 block 與 7 種非 block kind，拒收未知鍵與 manifest 專用鍵，由 `fw_spec` 與 `fw_spec_diff` 驗證）。
    - **BE3（對映與標準答案 1–4）**：**完成**（標準答案 1 `fw_spec_build`、2 `fw_spec_show`、3 `fw_spec_show` vs manifest、4 `fw_spec_apply` 171 個可讀註冊 0 edits 全數通過）。
    - **BE4（指令與舊旗標相容）**：**完成**（`fw spec schema/list/check/show/apply`、`fw scaffold --spec`，舊旗標沿用同一份產生器且輸出不變，`commands_doc` / `spec_doc` 通過）。
    - **BE5（修改組與單步 Undo）**：**完成**（一律 `--stdin-files`，編輯器新建、修改、D6 建置檔與 `writeAdapter` 全面走單一原子 `WorkspaceEdit` 並做 `TextDocument.version` 比對與 layout 存檔順序保護）。
    - **BE6（編輯器不放規則）**：**完成**（`form`/`forced_by`/致動者/Handler 矩陣格/BE7 level 全由 `fw spec check` 回傳，編輯器僅負責呈現）。
    - **BE7（2b 三級與保留本體）**：**完成**（第 1/2/3 級、局部子句／埠改寫、自定子句順序保留、唯一簽名更新、永不刪 method 本體、讀不懂唯讀回退與一檔多註冊皆通過單元、CTest 與真實 VS Code e2e）。
    - **BE8（跨檔改埠名與欄位名）**：**完成**（顯式 `renames` 不猜、解析器精確範圍替換＋記憶體重解析等價確認、壞檔拒絕、`hardware` 隱式補 `{ 新名: 舊名 }`、`params` `#/scope` 與 `KEY` 保護、`*.graph.layout.json` 原子同步與 `unmodified_notes`）。
    - **BE9（型別編輯器）**：**完成**（7 種非 block kind 完整建立與簡易 struct 局部修改、`FW_PARAMS` 雙處預設值同步與不一致拒絕、`FW_COW_TYPE`/`FW_TILE_TYPE`/`view`/`store`/`wire+adapter` 同步更新）。
    - **BE10（完整度測試）**：**完成**（`fw_spec_complete` ctest 掃描 `include/fw/` 所有註冊巨集與子句並對照 schema，通過）。
    - **BE11（版本相容）**：**完成**（主版本不符停用並提示更新／Rebuild Container；次版本較新保留未知選填鍵並由屬性面板自動繪出）。
    - **BE12（不完整的 spec）**：**完成**（未知型別以 `TODO_` 給 warning、面板標註 `{cpp}` 僅於建置時檢查、`fw_spec_diff` 差異測試通過）。
    - **BE13（manifest 只加欄位）**：**完成**（`fw_manifest` 維持 `kManifestVersion = 1`，補出 `coalesce` 與 `watches_file`）。
    - **BE14（畫布不變）**：**完成**（畫布仍僅放建置過的 block，新建／修改完畢走 `Build now` / `Apply & Build` 後上畫布）。
    - **BE15（移除舊問答與入口遷移）**：**完成**（全部 5 個入口均在真實 VS Code e2e 證明，`askNewBlock`、`askNewStruct`、`askNewHardware`、`scaffoldArgsOf` 已完全刪除）。
    - **計畫範圍備註（已獲使用者同意）**：`2a.6`（18 頁教學與 `tours` 截圖重做）依使用者 2026-12-03 決定保留由使用者自行重寫，因此略過第三階段「教學步驟重走」項目。
  - 已將實作後的規則寫回框架計畫 §4.9（[04-09-editor.md](framework/04-09-editor.md)）。

- 2026-12-24，使用者實測後的修正（分支 `fix/new-block-editor`）。規則寫回框架計畫 §4.9（[04-09-editor.md](framework/04-09-editor.md)），spec 的部分在[設計](2026-11-30-plan-block-editor-spec.md)的 §1.5、§3.1、§3.3、§3.6：
  - **使用者遇到的**（以 0.3.0-rc.7 逐一建立各種類）：
    - 左右兩側有相同的控制項；不能改的（型別 ID、namespace、handler 的 kind）給了輸入框，改了只得到錯誤；固定的選項要自己打字。
    - `wire` 與 TypeAdapter 是兩個獨立的開關，只開一個就不能用；`view` 的 `fn`、File Validator 看不出用途。
    - Handler 表和程式碼不一致：新加的埠與 period 的 handler 不在表裡，刪掉的又回來，有時整張表變成 Derived Signature；`+ Call` 之後一開始就是錯誤。
    - mcap driver 播哪個檔、每個輸出接哪個 topic，只能在文字模式寫。
    - 另外兩件：很長的錯誤訊息，滑鼠移過時只亮前面一段；group 分頁的 Auto layout 每按一次結果都不同。
  - **定案**：一件事只在一處編輯，左側是要建立的東西，右側只編輯選取的那一項；不能改的以文字呈現；選項固定或有範圍的一律是選單，附說明，長的有搜尋列。適用於全部 20 個種類，不只使用者點到的。
  - **原因與改法**：
    - Handler 表原本由頁面自己保管一份完整清單：動過一次就把 fw 當時推導出的全部寫進 spec，之後的埠、period 與刪掉的列由 fw 在程式碼裡補上，表裡卻沒有；刪光之後清單等於沒寫，整份又跳出來。現在列由 `derived.handlers` 給，spec 只放改過的；function 也是一列，Derived Signature 拿掉。
    - 埠改名逐字套用，中途和另一個埠同名時兩邊的 handler 併在一起：同名時先不套用。
    - fw 自己寫的 handler 原本不用呼叫埠：改成用到；沒有東西會呼叫時，錯誤訊息說要加什麼。
    - 選項的規則不寫在頁面裡，由 schema 的 `x-fw-when`、`x-fw-values`、`x-fw-types` 提供，`check_fw_spec.py` 逐條對照 `fw spec check`。
    - mcap 的 topic 由新的 `fw rec topics` 讀出，能不能播放與 `mcap_player` 用同一個判斷。
    - 錯誤清單繼承了工具列的不換行；group 分頁的腳位照方塊目前的位置排序後才交給 ELK，改成照檔案的順序。
  - **途中另外找到並修正的**：
    - `types/` 裡的 file validator 可能沒有註冊到：block 沒有呼叫 `<pkg>_fw_types` 裡的函式時，連結器（Ubuntu 預設 `--as-needed`）丟掉這個函式庫，圖的 `validate:` 就說它沒有註冊（只有 validator 的專案一定如此）。`fw_add_blocks()` 改成一律保留，`fw_pack` 測試多一個只有 validator 的套件。
    - 從畫布建立的 mcap driver 與 ROS 邊界，建置後沒有放上畫布，還說 manifest 裡沒有它（把 spec 的種類當成圖裡的鍵）。
    - 圖的 `New block…` 第一個清單只有 20 種裡的 7 種。
    - 數字欄位打不進 `0.05`、`-0.5`、`0.55` ms 與陣列的長度；字串的預設值 `5` 被當成數字。
    - 選單列出沒有標頭、不能用的型別；專案自己的 service 結構以 ID 寫入而被 fw 拒絕；`From robot.yaml` 處理不了 bool 與字串的清單。
    - `Apply` 或 `Reload` 之後的檢查結果被丟掉；唯讀的頁面沒有顯示勾選。
  - **同一頁用久了會變慢：沒有重現。** 在真的 VS Code 裡，同一頁反覆加入再移除輸入、輸出與 call 200 輪（600 次檢查），舊頁面與新頁面都沒有變慢：每次檢查約 14 ms，擴充功能的記憶體由 45 MB 到 48 MB；程式裡也沒有保存操作紀錄。推測是刪不完的 handler 讓頁面看起來記著舊的操作，加上當時本機正在跑其他壓力測試。再遇到時先看是「點擊」還是「等檢查」慢（方塊標題旁的 `checking…`）。
  - **驗證**（amd64，全部限制在 12 顆 CPU，同時不影響本機其他測試）：
    - CTest 217/217；壓力測試 `docker/stress.sh`：timing 的 65 支各 10 次（8 顆 CPU、8 支並行），0 失敗。
    - 編輯器單元測試 260/260；真的 VS Code：suite 119/119、`--e2e` 19/19；`lint/lint.sh` 乾淨。
    - Bombadil（`--explore --seconds 60 --seed 1`）七個檔共約 6000 步，沒有違反。
    - 真的頁面配真的 fw：20 個種類逐一開啟；使用者描述的操作在舊頁面重現、在新頁面消失。ekf_nav 錄一段、從 `bags/` 重播到結束。
    - 沒有跑：`gpu` 標籤的測試與真的 Isaac Sim（沒有動到模擬）。
  - **沒有做**：從圖裡移除 mcap driver 時留下 `use_sim_time: true`；`wire` 指向專案自己還沒建置的 `.msg` 時，訊息可以更清楚；教學頁（2a.6）裡描述舊問答的段落由使用者重寫時一併改。
