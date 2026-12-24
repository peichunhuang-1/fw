# Block 編輯器計畫：spec 的 schema（1.1 草案）

> 狀態：2026-11-30 定案。使用者確認了 §7 的全部 13 點，凍結為 `fw_spec` 1.0（BE2），之後的變更照 BE2 升版本。本文件是 [block 編輯器計畫](2026-11-30-plan-block-editor.md) 第一階段 1.1 的產出。
>
> 1.1（2026-11-30，計畫 1.4b，使用者確認）：輸入加上 `optional`（§1.2）。
>
> 1.2（2026-11-30，計畫 1.6，使用者確認 1.6 的設計草案）：欄位型別可以寫成 `{id, cpp}`，欄位的值可以是 JSON 陣列（§0.4）。版本紀錄見 §8。
>
> 1.3（2026-12-01，計畫 2a.1，使用者確認 D1–D2）：新增 `kind: "service"`（`request`、`response`）；`fw spec check --json` 補上 `--stdin-files` 與 `derived.files` 檔案預覽；`fw scaffold --spec` 補上 `--json`。版本紀錄見 §8。
>
> 2026-12-24：schema 的註記與 `derived` 增加內容（§3.1、§3.3），fw 自己寫的 handler 用到呼叫埠，`handlers: []` 算有寫（§1.5）。spec 的鍵沒有變，版本不升。
>
> 依據：
> - `fw/include/fw/` 的註冊巨集與關鍵字（`FW_IS_*`）；
> - `fw/docs/reference/macros.md`、`ports.md`，以及 concepts 各頁；
> - manifest 的 `write_block`（`fw/src/manifest.cpp`）；
> - params 的型別名稱（`fw/include/fw/params.hpp` 的 `type_name_of`）。
>
> 驗證（§6）：用一個原型 tokenizer 讀了 161 個檔。每個子句與選項都對應得到本草案的欄位。
>
> §7 是本草案自己做的決定，使用者已確認。

## 0. 共通的寫法

### 0.1 外層

```json
{ "fw_spec": "1.2", "kind": "algorithm", "name": "Ekf", "file": "algorithms/Ekf/Ekf.cpp" }
```

| 欄位 | 意義 |
|---|---|
| `fw_spec` | 版本，寫成「主.次」（BE2、BE11）。讀的時候接受任何 1.x |
| `kind` | 種類，見 §1.1 與 §2 |
| `name` | block：註冊名稱，也就是函式或 class 的名稱。struct：C++ 名稱，不含 namespace |
| `namespace` | 只有 struct 有。block 照現在 scaffold 的寫法放在匿名 namespace |
| `file` | 新建時選填，預設位置依 kind 決定（§7 第 12 點）。讀出時一定有 |
| `hints` | 只在建立新檔時使用的提示，不寫進註冊；目前只有 driver 迴圈的週期。`fw spec show` 讀不回來，不列入標準答案 2 的比對 |
| `derived` | `fw spec check` 推導出的結果（§3.3）。送回 fw 時會被忽略 |

### 0.2 型別

```json
{ "id": "sensor_msgs/msg/Imu", "cpp": "sensor_msgs::msg::Imu" }
```

- **輸入**：只給 `id` 就夠了，C++ 名稱與 `#include` 由 `fw types` 決定。只給 `cpp` 時照原樣寫，不加 include；這種情況可能編譯不過（BE12）。
- **讀出**：`cpp` 是檔案裡的寫法。`id` 依序用以下方式求得，前一種不成立才試下一種：
  1. 內建型別；
  2. 完整名稱，查 `fw types`；
  3. 檔案裡的 `using X::Y;` 或 `using Y = X::Y;`；
  4. 沒有加限定的名稱：用檔案所在的 namespace 與 `using namespace` 篩選，`fw types` 裡只剩一個候選時採用。

  都不成立時，只有 `cpp`。
- FW_PARAMS 與 FW_HARDWARE 的 ID 就是 C++ 名稱，和 `fw types` 一致。

計畫 1.6a 補充（`cpp` 寫得出來了）：
- **標準形式**：check 和 show 給出同樣的寫法：fw 認得的型別一律給 `id`；只有檔案的寫法和 fw 寫出的不同時，才保留 `cpp`。所以 `{"cpp": "double"}` 讀成 `{"id": "fw/float64"}`。
- **只給 `cpp`**：照原樣寫。include 由 `fw types` 以這個 C++ 名稱找出所在的標頭；專案自己的服務 struct（見 §1.4）用它的 `Request` 找。找不到時不加 include，`check` 給 warning（BE12）。
- **只收 `id` 的地方**：ROS 服務的 `srv` 與 type 的 `wire`，因為 fw 要由 ID 判斷 `.srv`、`.msg`，並寫出它們的 C++。這兩處給了 `cpp` 是錯誤。
- **warning**：fw 叫不出名字的 ID（寫成 `TODO_`），以及找不到標頭的 `cpp`。都只是 warning，檔案照寫（§3.3）。

### 0.3 數值

- **字面值**：JSON 的數字、布林或字串。
- **`{"cpp": "<原文>"}`**：讀出時遇到常數或運算式就用這種。`INIT` 的值一律是這種，因為它是一段 C++ 運算式，例如 `ekf_nav::EkfState{}`。
- **時間**：ns 的整數，或 `{"cpp": ...}`。`MAX_WAIT` 另外可以寫 `"unbounded"`。產生程式時寫成 `std::chrono::<單位>(n)`，取能整除的最大單位。
- **欄位的 list**（1.2）：欄位型別是 `T[]` 或 `T[N]` 時，`default` 與 `init` 可以寫成 JSON 陣列，例如 `[1, 0, 0]`，寫成 C++ 的 `{1.0, 0.0, 0.0}`。讀出時，每個值都是字面值的 `{...}` 會給成 JSON 陣列。埠的 `INIT` 不收陣列。

### 0.4 欄位的型別（FieldType）

params、hardware、type、msg 的欄位共用同一種寫法，也就是 manifest 的 params 已經在用的名稱（`type_name_of`）：

| 寫法 | C++ |
|---|---|
| `bool`、`string` | `bool`、`std::string` |
| `float32`、`float64` | `float`、`double` |
| `int8`…`int64`、`uint8`…`uint64` | `int32` 寫成 `int`；其他寫成 `std::int64_t` 這類 |
| `T[]` | `std::vector<T>` |
| `T[N]` | `std::array<T, N>` |
| 型別 ID | 另一個 struct、`.msg` 或列舉，C++ 名稱由 `fw types` 決定 |
| `{"cpp": "..."}` | 照寫，例如 `fw::TiledMap<std::int64_t, Tile>` |

`int32` 寫成 `int`、`float64` 寫成 `double`，是為了讓舊的 `--field x:int` 產生的檔案逐位元組不變（1.2 的驗證）。

計畫 1.6a 補充（fw_spec 1.2，使用者確認）：
- **`{id, cpp}`**：欄位型別也可以寫成物件，同埠的型別（§0.2）。`id` 是上表的寫法，`cpp` 是檔案的寫法，fw 寫檔時照 `cpp`。例如 ekf_nav 的 `double cov[9]` 讀成 `{"id": "float64[9]", "cpp": "double[9]"}`，寫回時仍是 C 陣列。只給 `cpp` 表示 fw_spec 沒有對應的寫法，例如 `long`、`fw::TiledMap<std::int64_t, Tile>`。
- **其他數字**：寫成固定寬度的型別，例如 `uint8` 寫成 `std::uint8_t`；`float32` 寫成 `float`。
- **疊起來**：後綴由左往右套，`float64[3][]` 是 `std::vector<std::array<double, 3>>`。C 陣列 `T x[A][B]` 是 A 個「B 個 T」，所以是 `T[B][A]`。
- **值**：
  - 照型別檢查：整數要在該寬度的範圍內（`int64` 的最小值除外，它在 C++ 沒有字面值）；`int32`、`float32`、`float64`、`bool`、`string` 的規則和旗標相同。
  - 超過 `int64` 的 `uint64` 寫成帶 `u` 的字面值，讀出時是 `{cpp}`。
  - 型別 ID 與只給 `cpp` 的欄位，值只能寫成 `{cpp}`。
- **沒給值的成員**：數字寫 `= 0`、bool 寫 `= false`，N 個的陣列寫 `= {}`，其他不寫。
- **各 kind 的限制**：
  - params：數字、bool、string，以及它們的 list（可以疊）；巢狀 FW_PARAMS 是 1.6b。
  - hardware：數字、bool、string，或一層數字的 list（框架的規則）。
  - params 與 hardware 的欄位要有 `id`，因為 YAML 照型別讀。
  - type 的欄位不限。
- **show 的讀法**：
  - 一行宣告多個成員（`double x = 0, y = 0;`）讀成多個欄位；fw 寫檔時一行一個。
  - `{...}` 的初始值照讀。
  - 只讀「本體全是成員宣告」的 struct（BE9）。
  - 在另一個 struct 裡面的 struct（服務的 `Request`、`Response`）會說明原因，不當成 type 讀。

### 0.5 名稱與順序

- **名稱**：一律是 C++ 識別字。
- **同一個 block 內**：輸入、輸出、資源、呼叫、服務的埠名彼此不能重複。
- **BT leaf**：埠不能叫 `name`、`child` 或 `children`。
- **陣列的順序**：就是註冊裡的順序，也是參數的順序。
- **比對時**：埠一般依名稱比對；但順序有意義的地方照順序比，包括 function 形式的參數、`ON_SYNC` 的那一組埠、`USES` 和 `EMITS`。

## 1. block

### 1.1 種類與形式

| `kind` | 註冊 | `form` | 可以有的部分 |
|---|---|---|---|
| `algorithm` | `FW_REGISTER_ALGORITHM`、`_CLASS` | `function` 或 `class` | inputs、outputs、resources、calls、serves、handlers、period、options |
| `bt_action` | `FW_REGISTER_BT_ACTION`、`_CLASS` | `function` 或 `class` | inputs（latest、inout）、outputs、resources、options（threads）；class 時有 handlers（tick） |
| `bt_stateful` | `FW_REGISTER_BT_ACTION_CLASS`，帶 `ON_START`、`ON_RUNNING`、`ON_HALTED` | 固定 `class` | 同 `bt_action`；handlers 是 start、running、halted |
| `bt_condition` | `FW_REGISTER_BT_CONDITION`、`_CLASS` | `function` 或 `class` | inputs（latest）、resources（read）；class 時有 handlers（tick） |
| `device` | `FW_REGISTER_DEVICE` | 固定 `class` | inputs（latest 是參數、trigger 是它要寫的）、outputs（它讀的）、handlers（read、data、生命週期）、period |
| `driver` | `FW_REGISTER_DRIVER` | 固定 `function` | params、outputs、`hints.loop_period` |
| `mcap_driver` | `FW_REGISTER_MCAP_DRIVER` | 沒有程式 | outputs |
| `fs_plugin` | `FW_REGISTER_FS_PLUGIN` | 固定 `class` | prefix、one_instance、params、inputs（trigger，即寫入的埠）、outputs、handlers（data、eos、生命週期、file_changed） |
| `ros_input` | `FW_REGISTER_ROS_INPUT` | 沒有程式 | outputs |
| `ros_output`、`tf_output` | `FW_REGISTER_ROS_OUTPUT`、`FW_REGISTER_TF_OUTPUT` | 沒有程式 | inputs（trigger） |
| `ros_service_in` | `FW_REGISTER_ROS_SERVICE_IN` | 只有錯誤處理函式 | srv、on_error |
| `ros_service_out` | `FW_REGISTER_ROS_SERVICE_OUT` | 沒有程式 | srv |

- **ROS 邊界與 mcap driver**（計畫 1.5a 補充）：
  - 只寫註冊；topic、服務名稱與檔案都寫在圖上。
  - ROS output、TF output 的輸入都是 trigger。這些埠的 `queue`、`max_wait`、`init` 這版還寫不出來，QoS 寫在圖的 `topics:` 裡。ROS input、mcap driver 的輸出可以有 `stream`。
  - 埠的型別要能走 ROS：`.msg`，或註冊時帶 `.msg` 形式的型別。`fw types` 列為 in-process 的不行。TF output 只接受 `geometry_msgs/msg/TransformStamped` 與 `tf2_msgs/msg/TFMessage`。
  - `srv` 是 `.srv`。`ros_service_in` 的 `on_error` 可以不寫；不寫時外部呼叫者在圖內呼叫失敗時收不到回應，`fw check` 會警告。
- **fs plugin**（計畫 1.5b 補充）：
  - 固定是 class，回呼的第一個參數都是 `fw::PluginContext&`，沒有 `uses`、`emits`，由 `ctx.emit` 送出。
  - `inputs` 是寫入埠（trigger），每個都要有 `queue`。
  - `params` 是 plugin 自己的 FW_PARAMS 結構，和 driver 一樣不算 `inputs`。
  - spec 沒寫 handler 時，fw 補上每個寫入埠、每個服務埠各一個，有輸出時再加 `on_configure`。
- **致動者**不是一種 kind。只要有輸出設了 `device: true`，它就是致動者（BE6 由 fw 推導），fw 會據此產生 `SAFE_STOP`。
  - 計畫 1.8c 補充：algorithm 給了 `safe_stop` handler、卻沒有寫 device 的輸出，也是致動者，只是 `SAFE_STOP` 不送東西（例如 test_device 的 Lamp）。`register.hpp` 接受這種寫法；差異測試發現 spec 原本寫不出來。
- **只有一個處理函式的 class**（`operator()`，例如 Keyframer）寫成 `form: "class"` 且不寫 `handlers`。這時規則和 function 形式相同，差別在成員會保留狀態。
  - 它也可以有生命週期回呼，例如 ekf_nav 的 SpeedPid 有 `ON_ACTIVATE`。這時 `handlers` 只列這些回呼，處理資料的 `operator()` 不列：觸發埠寫在 `INPUTS` 裡，就表示由 `operator()` 處理。這沒有歧義，因為有多個處理函式的 class，其 `INPUTS` 只能放 latest 埠。（1.3 讀 ekf_nav 時補上的說明。）

### 1.2 輸入

```json
{ "name": "gps", "type": { "id": "sensor_msgs/msg/NavSatFix" }, "role": "trigger",
  "queue": { "depth": 16, "policy": "drop_oldest" } }
```

| 欄位 | 對應的註冊 | 限制 |
|---|---|---|
| `role` | `trigger`、`latest`、`sync`、`inout` | `inout` 只用於 BT leaf |
| `queue` | `QUEUE(n, drop_oldest)` 或 `drop_newest` | 只用於 trigger 與 sync；fs plugin 的寫入埠一定要有 |
| `max_wait` | 埠上的 `MAX_WAIT(t)`，或 `fw::unbounded` | 只用於 trigger |
| `init` | `INIT(v)` | 只用於 latest |
| `coalesce` | `COALESCE` | 只用於 fs plugin 的 trigger |
| `watchdog` | `WATCHDOG("埠", t)` | 只用於致動者的命令埠 |
| `optional` | 參數寫成 `fw::Optional<const T&>`（1.1） | 只用於 latest，而且只用於只有一個處理函式的 block：function 形式與 `operator()`。有 handler 的 class 改寫在 handler 的 `uses[].optional` |

觸發埠也列在 `inputs` 裡，handler 用名稱指到它（§7 第 1 點）。產生註冊時由 fw 決定每個埠放在哪裡：

| 形式 | 埠放在哪裡 |
|---|---|
| function 形式、只有一個處理函式的 class | 全部放 `INPUTS` |
| 有多個 handler 的 class | latest 放 `INPUTS`，trigger 放 `ON`，sync 放 `ON_SYNC` |
| 緊急停止的輸入 | 放 `ON_EMERGENCY` |

### 1.3 輸出

| 欄位 | 對應的註冊 | 限制 |
|---|---|---|
| `stream` | `STREAM(n)` | |
| `guaranteed` | `GUARANTEED` | 只用於 fs plugin |
| `device` | 由 `SAFE_STOP` 送出的停止值，也就是寫 device 的輸出 | 只用於 algorithm（class） |

### 1.4 資源、呼叫、服務

| 部分 | 欄位 | 對應的註冊 |
|---|---|---|
| `resources[]` | `name`、`type`、`access`（`read`、`write`、`read_write`）、`nonblocking` | `RESOURCES((埠, T, read, NONBLOCKING))`。`read_write` 只用於 `fw::File`；`nonblocking` 只能搭配 `read` |
| `calls[]` | `name`、`srv`、`max_inflight`、`timeout` | `CALLS((埠, Srv, MAX_INFLIGHT(n), TIMEOUT(t)), &C::fn, ...)`，同時要有一個 `reply` handler |
| `serves[]` | `name`、`srv` | `SERVES((埠, Srv), &C::fn, ...)`，同時要有一個 `serve` handler |

計畫 1.4c 補充（2026-11-30）：
- `srv` 是 `.srv` 的 ID（`<套件>/srv/<名稱>`），C++ 寫成 `<套件>::srv::<名稱>`。專案自己定義的服務（帶 `Request`、`Response` 的 struct）在 type 的 `cpp` 能寫之後才產生（1.6）；`fw spec show` 讀到時只給 `cpp`。
- 計畫 1.6a：專案自己的服務寫成 `{"cpp": "ekf_nav::AddSrv"}`，include 由它的 `Request` 在 `fw types` 裡的標頭決定。建立這種 struct 本身留到 2a（使用者 2026-11-30 決定：之後要能生成）。
- `MAX_INFLIGHT` 沒寫時是 1，`TIMEOUT` 沒寫時是 1 s（`calls.md`）。fw 只寫 spec 有寫的。
- 只有 class 能呼叫或提供服務：spec 有 `calls` 或 `serves` 而沒寫 `form` 時，form 是 class；寫明 `function` 是錯誤。

### 1.5 handler（class 形式）

```json
{ "kind": "data", "method": "on_imu", "triggers": ["imu"], "uses": [{ "port": "params" }], "max_wait": "unbounded" }
```

每一種 handler 都有這幾個共通欄位：
- `method`：成員函式的名稱；
- `uses`：`[{ "port", "optional" }]`，可以是 latest 輸入、資源或呼叫埠；`optional` 只用於 latest，表示參數是 `fw::Optional`；
- `emits`：會送出的輸出；
- `max_wait`。

產生的簽名，參數照下表的順序排。

| `kind` | 子句 | 專屬欄位 | 參數順序 |
|---|---|---|---|
| `data` | `ON` | `triggers`（一個 trigger 埠） | 觸發 → USES → EMITS |
| `sync` | `ON_SYNC` | `triggers`（一組 sync 埠） | 每個 sync 埠 → USES → EMITS |
| `sync_timeout` | `SYNC_TIMEOUT(t, ...)` | `timeout` | 每個 sync 埠的 `fw::Optional` → USES → EMITS |
| `period` | `ON_PERIOD(t, ...)` | `period`、`catchup` | USES → EMITS |
| `eos` | `ON_EOS` | | USES → EMITS |
| `configure`、`activate`、`deactivate`、`cleanup` | `ON_CONFIGURE` 等 | | USES |
| `reply` | `CALLS` | `call` | `const fw::Reply<Srv>&` → USES → EMITS |
| `serve` | `SERVES` | `serve` | Request → `fw::Responder<Srv>` → USES → EMITS |
| `emergency` | `ON_EMERGENCY` | `triggers`（一個） | 觸發 → USES；回傳 `bool` |
| `safe_stop` | `SAFE_STOP` | 不寫 `emits`：由輸出的 `device` 決定 | `fw::StopReason` → USES → EMITS |
| `read` | device 的 `ON_READ` | | `fw::ReadContext&` → USES |
| `tick` | BT 的 `ON_TICK` | | USES → EMITS；回傳 `fw::bt::Status` |
| `start`、`running`、`halted` | `ON_START` 等 | | USES → EMITS |
| `file_changed` | fs plugin 的 `ON_FILE_CHANGED` | | `fw::PluginContext&` |

另外：
- **fs plugin** 的回呼，第一個參數都是 `fw::PluginContext&`，而且不接受 `USES`、`EMITS`。
- **handler 用到呼叫埠時**，產生的簽名第一個參數是 `fw::Context&`（§7 第 9 點）。
- **function 形式**沒有 `handlers`。它唯一的函式參數依序是 `[fw::Context&]` → inputs → resources → outputs。觸發它的來源只能有一個：一個 trigger 輸入、一組 sync 輸入，或者 `period`。

照 spec 寫出 handler 的規則（計畫 1.4b 實作時補上，2026-11-30）：
- **沒寫的就是沒有**：handler 沒寫 `uses`、`emits`，就是不用、不送。§1.7 的例子就是這樣寫的；`fw spec check` 輸出的 spec 也省略空的清單，所以送回 fw 時意思不變。
- **fw 補上的**：
  - 沒寫 `method` 時用 fw 的名稱：`on_<觸發埠>`、`on_synced`、`on_sync_timeout`、`on_period`、`on_eos`、`on_configure` 等；device 是 `write_<埠>`、`read`、`open`（configure）、`close`（cleanup）；致動者是 `safe_stop`；BT 是 `tick`、`start`、`running`、`halted`。
  - sync 與 sync_timeout 的 `triggers` 就是 sync 那一組，可以不寫；寫了就要照輸入的順序。
  - 某個觸發來源（trigger 輸入、sync 那一組、period）沒有 handler 時，fw 寫上自己的：用到全部 latest、資源與呼叫埠（2026-12-24 起含呼叫埠）、送出全部輸出（1.2 起旗標的寫法）。致動者的 `SAFE_STOP`、device 的 `read` 與寫入、BT 的 `tick` 或 `start`、`running`、`halted` 也一樣。
  - device 的 `open`、`close` 與 fs plugin 的 `configure` 只在 spec 完全沒寫 `handlers` 時補上；`handlers: []` 算有寫，就是不要它們（2026-12-24）。
  - `SAFE_STOP` 與 `ON_HALTED` 用到的 latest 輸入一定是 `fw::Optional`：沒寫 `optional` 時 fw 補上，寫 `false` 是錯誤。
- **順序由 fw 決定**，和 spec 裡的順序無關：
  - algorithm：data（照觸發埠在 inputs 的順序）、sync、sync_timeout、period、emergency、safe_stop、eos，然後生命週期（configure、activate、deactivate、cleanup）；
  - device：read、data、生命週期；
  - BT：tick 或 start、running、halted，然後生命週期。
- **form**：spec 有 `handlers` 而沒寫 `form` 時，form 是 class；寫明 `function` 則是錯誤。
- **`operator()`**（§1.1）：`form` 寫明 `class`、只有一個觸發來源、而且沒有 data、sync、sync_timeout、period、emergency handler 時，處理函式是 `operator()`。致動者只有一個命令時也可以這樣寫。沒寫 `form` 而被規則迫成 class 的，照上面補上 fw 的 handler。
- **生命週期回呼**：algorithm、致動者、device、BT leaf 都可以有（register.hpp 接受）。致動者沒有 `eos`。生命週期回呼不能用 BT 的 inout 埠。
- **reply 與 serve**（計畫 1.4c）：
  - reply handler 用 `call` 指到它的呼叫埠，serve handler 用 `serve` 指到它的服務埠。每個呼叫埠、服務埠各一個。spec 沒寫時 fw 補上：`on_<埠>_reply`、`on_<埠>`，用到全部 latest 與資源、送出全部輸出。
  - handler 用到呼叫埠，就是它要呼叫（`ctx.call`）。這個埠不產生參數；簽名的第一個參數是 `fw::Context&`（§7 第 9 點）。資料結束、生命週期與 `SAFE_STOP` 不能用呼叫埠；服務埠只屬於它的 serve handler。
  - 每個呼叫埠都要有 handler 用到它，否則沒有人會呼叫（register.hpp 的 `all_calls_used`）。fw 補上的 handler 之中，觸發輸入、sync 那一組與 period 的會用到每個呼叫埠；都沒有這些來源時，改由 serve handler 用到。reply handler 不用（2026-12-24；原本都不用，新加的呼叫埠因此一開始就是錯誤）。
  - `max_wait` 也可以寫在 reply、serve handler 上，對應到呼叫埠、服務埠的 `MAX_WAIT`。
  - 有呼叫埠或服務埠的 class 不寫成 `operator()`。

### 1.6 block 層級的其他欄位

| 欄位 | 對應的註冊 | 說明 |
|---|---|---|
| `period` | `PERIOD(t, catchup)` | `{ "period": ns, "catchup": bool }`。用於沒有觸發輸入的 function 形式，以及 device 在 group 外讀取的預設週期 |
| `options` | `OPTIONS(...)` | `threads`、`reentrant`（即 `FW_REENTRANT`）、`restart_process`、`sync_exact`、`sync_slop`、`max_wait`。規則（計畫 1.4c）：`threads` 至少 1；`reentrant` 只用於只有一個處理函式的 block（function 形式、`operator()`）；`sync_exact` 與 `sync_slop` 互斥，而且 block 要有 sync 輸入（`fw check` 的規則，提前說）；BT leaf 只有 `threads`。fw 把 `OPTIONS` 寫在註冊的最後 |
| `params` | driver 與 fs plugin 的 `PARAMS(T)` | 一個型別 |
| `prefix`、`one_instance` | fs plugin 的 `PREFIX("x")`、`ONE_INSTANCE` | |
| `srv`、`on_error` | ROS service 的第二、第三個參數 | `on_error` 會產生 `void fn(fw::CallStatus, const std::string&, Srv::Response&)` |
| `hints.loop_period` | 不是註冊，而是 driver 函式本體裡 `ctx.sleep_period(...)` 的值 | |

### 1.7 例子（取自 ekf_nav 實際的檔案）

**Ekf**（`algorithms/Ekf/Ekf.cpp`）。`pose`、`status` 的 `cpp` 是檔案裡的別名，靠檔案裡的 `using` 解析出 `id`：

```json
{
  "fw_spec": "1.0", "kind": "algorithm", "name": "Ekf", "form": "class",
  "inputs": [
    { "name": "params", "type": { "id": "ekf_nav::EkfParams" }, "role": "latest" },
    { "name": "imu", "type": { "id": "sensor_msgs/msg/Imu" }, "role": "trigger" },
    { "name": "odom", "type": { "id": "nav_msgs/msg/Odometry" }, "role": "trigger" },
    { "name": "gps", "type": { "id": "sensor_msgs/msg/NavSatFix" }, "role": "trigger",
      "queue": { "depth": 16, "policy": "drop_oldest" } },
    { "name": "corr", "type": { "id": "ekf_nav/Correction" }, "role": "trigger",
      "queue": { "depth": 8, "policy": "drop_oldest" } }
  ],
  "outputs": [
    { "name": "state", "type": { "id": "ekf_nav/EkfState" } },
    { "name": "pose", "type": { "id": "geometry_msgs/msg/PoseWithCovarianceStamped", "cpp": "PoseWithCovarianceStamped" } },
    { "name": "status", "type": { "id": "ekf_nav/msg/EkfStatus", "cpp": "EkfStatus" } }
  ],
  "serves": [{ "name": "reset", "srv": { "id": "std_srvs/srv/Trigger" } }],
  "handlers": [
    { "kind": "activate", "method": "on_activate" },
    { "kind": "data", "method": "on_imu", "triggers": ["imu"], "uses": [{ "port": "params" }], "max_wait": "unbounded" },
    { "kind": "data", "method": "on_odom", "triggers": ["odom"], "uses": [{ "port": "params" }] },
    { "kind": "data", "method": "on_gps", "triggers": ["gps"], "uses": [{ "port": "params" }] },
    { "kind": "data", "method": "on_corr", "triggers": ["corr"], "uses": [{ "port": "params" }] },
    { "kind": "period", "method": "on_period", "period": 20000000, "emits": ["state", "pose", "status"] },
    { "kind": "eos", "method": "on_eos", "emits": ["status"] },
    { "kind": "serve", "method": "on_reset", "serve": "reset" }
  ]
}
```

**WheelMotors**（致動者）。`hw` 是 FW_HARDWARE；`WATCHDOG("cmd", std::chrono::milliseconds(50))` 寫成 50000000 ns：

```json
{
  "fw_spec": "1.0", "kind": "algorithm", "name": "WheelMotors", "form": "class",
  "inputs": [
    { "name": "hw", "type": { "id": "ekf_nav::DriveGeometry" }, "role": "latest" },
    { "name": "cmd", "type": { "id": "ekf_nav/WheelSpeeds" }, "role": "trigger", "watchdog": 50000000 },
    { "name": "estop", "type": { "id": "std_msgs/msg/Bool" }, "role": "trigger" }
  ],
  "outputs": [{ "name": "out", "type": { "id": "ekf_nav/MotorCommand" }, "device": true }],
  "handlers": [
    { "kind": "data", "method": "on_cmd", "triggers": ["cmd"], "uses": [{ "port": "hw" }], "emits": ["out"] },
    { "kind": "emergency", "method": "on_estop", "triggers": ["estop"] },
    { "kind": "safe_stop", "method": "safe_stop" }
  ]
}
```

**WheelBus**（device）：

```json
{
  "fw_spec": "1.0", "kind": "device", "name": "WheelBus",
  "inputs": [
    { "name": "params", "type": { "id": "ekf_nav::DriveParams" }, "role": "latest" },
    { "name": "cmd", "type": { "id": "ekf_nav/MotorCommand" }, "role": "trigger" }
  ],
  "outputs": [{ "name": "speeds", "type": { "id": "ekf_nav/WheelSpeeds" } }],
  "handlers": [
    { "kind": "read", "method": "read", "uses": [{ "port": "params" }] },
    { "kind": "data", "method": "write", "triggers": ["cmd"] }
  ]
}
```

**GoTo**（`bt_stateful`）與 **nav_reset_in**（`ros_service_in`）：

```json
{
  "fw_spec": "1.0", "kind": "bt_stateful", "name": "GoTo",
  "inputs": [
    { "name": "pose", "type": { "id": "geometry_msgs/msg/PoseWithCovarianceStamped", "cpp": "PoseWithCovarianceStamped" }, "role": "latest" },
    { "name": "goal", "type": { "id": "ekf_nav/Goal" }, "role": "latest" }
  ],
  "outputs": [{ "name": "cmd", "type": { "id": "geometry_msgs/msg/Twist", "cpp": "Twist" } }],
  "handlers": [
    { "kind": "start", "method": "start", "uses": [{ "port": "pose" }, { "port": "goal" }], "emits": ["cmd"] },
    { "kind": "running", "method": "running", "uses": [{ "port": "pose" }, { "port": "goal" }], "emits": ["cmd"] },
    { "kind": "halted", "method": "halted", "emits": ["cmd"] }
  ]
}
```

```json
{ "fw_spec": "1.0", "kind": "ros_service_in", "name": "nav_reset_in",
  "srv": { "id": "std_srvs/srv/Trigger" }, "on_error": "reset_failed" }
```

## 2. 型別與其他註冊

### 2.1 params

```json
{
  "fw_spec": "1.0", "kind": "params", "name": "ControllerParams", "namespace": "app",
  "groups": [
    { "name": "motion", "persist": "ask", "apply_immediate": false },
    { "name": "debug", "persist": "never", "apply_immediate": false }
  ],
  "fields": [
    { "name": "mode", "type": "string", "group": "motion", "desc": "slow or fast" },
    { "name": "max_speed", "type": "float64", "group": "motion", "min": 0, "max": 500 },
    { "name": "verbose", "type": "bool", "group": "debug", "default": false },
    { "name": "scale", "type": "float64", "default": 1.0 }
  ]
}
```

- 欄位的名稱和 manifest 的 params 相同：`key`（即 `KEY`）、`group`、`default`、`min`、`max`（即 `RANGE`）、`desc`、`unit`。群組有 `persist`、`apply_immediate`。
- `default` 會同時寫進成員的初始值和 `DEFAULT(...)`（BE9）。
- 欄位的型別照 §0.4，也可以是另一個 FW_PARAMS 結構（YAML 裡寫成巢狀的 map）。

計畫 1.6b 的決定（2026-11-30，使用者確認 1.6 的設計草案）：
- **RANGE**：
  - `min` 與 `max` 要一起給，因為 `RANGE` 一定帶兩個值；兩者都必須是數字，且 `min ≤ max`。
  - 只能用在數字或數字的 list 上，這是框架的規則。
  - 有 `default` 時，它要落在範圍內。
  - 檔案裡的 `RANGE` 不是字面值時，show 會說明原因。
- **GROUP**：
  - 欄位用 `group` 指定所屬的群組，`groups` 給群組的選項。
  - 有欄位用到、但沒列在 `groups` 裡的群組，選項用預設值（`persist: ask`、不立即套用）。
  - `check` 輸出時一律把每個群組列出來；列了卻沒有欄位的群組是錯誤。
- **順序**：同一群組的欄位排在一起，位置在該群組第一個欄位處。struct 成員與 FW_PARAMS 都照這個順序寫，`check` 給出的 spec 也照這個順序，和 handler 一樣由 fw 定出標準順序。
- **KEY**：每個欄位在 YAML 裡的鍵（有 `key` 就用 `key`，否則用名稱）不能重複。標準答案 3 依 YAML 的鍵和 manifest 比對。
- **巢狀 FW_PARAMS**：欄位型別是它的 C++ 名稱；它的 `default` 只能寫成 `{cpp}`，也不能有 `RANGE`；它自己的 GROUP 不生效（框架的規則）。
- **unit**：params 的 `unit` 可以是任意一行文字，因為框架不檢查；hardware 的照 `fw/units.hpp`。
- **DESC**：一行文字，寫進 C++ 字串時加上跳脫。

### 2.2 hardware

和 params 的寫法相同，差別如下：
- 數字一定要有 `unit`；
- 沒有 `default`，也沒有 `groups`；
- 欄位只能是數字、數字的 list（`float64[]`）、`bool` 或 `string`。

計畫 1.6b 補充：hardware 也沒有 `min`、`max`（框架：「a FW_HARDWARE field has no RANGE」）；`desc` 與 `key` 和 params 相同。

### 2.3 type

以 `types/grid.hpp` 為例：

```json
{
  "fw_spec": "1.0", "kind": "type", "name": "Grid", "namespace": "ekf_nav", "id": "ekf_nav/Grid",
  "fields": [
    { "name": "resolution", "type": "float64", "init": 0.2 },
    { "name": "version", "type": "uint64", "init": 0 },
    { "name": "tiles", "type": { "cpp": "fw::TiledMap<std::int64_t, Tile>" } }
  ],
  "view": { "msg": { "id": "ekf_nav/msg/GridSummary" }, "fn": "ekf_nav::grid_summary" },
  "cow": true
}
```

| 欄位 | 對應的註冊 |
|---|---|
| `id` | `FW_REGISTER_TYPE(T, "pkg/Name")` |
| `fields[].init` | 成員的初始值 |
| `wire` | `FW_REGISTER_TYPE` 的第三個參數：跨框時改用這個 `.msg` 傳送 |
| `adapter` | `true` 時寫 TypeAdapter。新建的型別寫在它自己的標頭裡（同現在的 `--kind type --to`）；替既有的型別加上（2b，同現在的 `--kind adapter`）時，另外寫 `types/<name>_ros.hpp` |
| `view` | `VIEW(msg, &fn)`，並產生 fn 的空殼 |
| `cow` | `FW_COW_TYPE`：依宣告順序列出全部成員（框架規定） |
| `tile` | `"checked"` 是 `FW_TILE_TYPE`（全部成員），`"unchecked"` 是 `FW_TILE_UNCHECKED` |
| `store` | `true` 時在 `types/<name>.cpp` 寫 `fw_save` / `fw_load` 的空殼 |

修改既有的 type（2b）只限「本體全是成員宣告」的 struct（BE9）。

計畫 1.6c 的決定（2026-11-30，使用者確認 1.6 的設計草案）：
- **view**：
  - `{msg, fn}` 兩者都必填，和 `wire` 不能同時給（兩者都是 `FW_REGISTER_TYPE` 的第三個參數）。
  - `msg` 是 `.msg` 的 ID，可以是專案自己的；這時需要 rosidl，寫在 `build` 裡。
  - `fn` 的標準寫法是 `ns::fn`；只給 `fn` 時由 fw 補上 namespace。
  - fw 在標頭宣告 `void fn(const T&, Msg&);`，並在 `types/<name>.cpp` 寫出它的空殼。
- **store**：fw 在標頭宣告 `fw_save`、`fw_load`，空殼寫在 `types/<name>.cpp`；有 view 時兩者寫在同一個 `.cpp`，`derived.writes` 列出兩個檔。
- **cow**：
  - 在 namespace 之後寫 `FW_COW_TYPE`，依序列出每個欄位。
  - `string` 與 `T[]` 欄位直接拒絕，因為框架的 `static_assert` 也會拒絕；型別 ID 與 `{cpp}` 欄位交給建置去檢查。
  - 至少要有一個欄位。
- **tile**：`checked` 在 namespace 內寫 `FW_TILE_TYPE`，列出每個欄位；`unchecked` 寫 `FW_TILE_UNCHECKED`。欄位的檢查交給建置。
- **show** 讀 `FW_COW_TYPE`、`FW_TILE_*`、`VIEW`，以及標頭裡 `fw_save`、`fw_load` 的宣告。`FW_COW_TYPE` 沒有依序列出全部成員時說明原因。1.6c 之前，有 `fw_save` 或 `fw_load` 的 type 會說明原因，不會讀成沒有 store 的 type。

計畫 1.6c 實作時的補充：
- `FW_COW_TYPE(...)` 寫在 namespace 之後、`FW_REGISTER_TYPE` 之前；`FW_TILE_TYPE(...)`、`FW_TILE_UNCHECKED(...)` 寫在 namespace 內，用不加限定的名稱。三者都要加 `;`（巨集以 `static_assert` 結尾）。
- `types/<name>.cpp` 只放 view 與 store 的函式本體（各帶 TODO），開頭 include 它自己的標頭；`derived.signatures` 列出這些函式，宣告在標頭裡。
- show 認得這個型別的 `FW_TILE_*` 時，比對的是它的名稱（寫在 namespace 內）或完整名稱。

### 2.4 enum、msg、file validator

```json
{ "fw_spec": "1.0", "kind": "enum", "name": "Mode", "namespace": "learn", "id": "learn/Mode", "values": ["AUTO", "MANUAL"] }
```

這會寫出 `enum class Mode { AUTO, MANUAL };` 與 `FW_ENUM`。

計畫 1.6c 的決定（enum）：
- `values` 只有名稱：C++ 識別字、不重複、1 到 24 個。
- 檔案是 `types/<name>.hpp`：namespace 內的 `enum class`，加上全域的 `FW_ENUM`；ID 是 `<套件>/<Name>`。
- show 遇到明寫數值（`A = 3`）或指定底層型別（`: std::uint8_t`）的 enum 會說明原因，因為 spec 沒有地方放這兩項。
- FW_ENUM 列的名稱必須和 enum 的成員依序一致。
- 計畫 1.6c 實作時的補充：`fw types` 原本只從還沒建置的標頭讀 `FW_PARAMS`、`FW_HARDWARE`、`FW_REGISTER_TYPE`，現在也讀 `FW_ENUM`（連同名稱）。所以剛寫出的 enum 立刻就能當欄位或埠的型別，不必先建置。

```json
{ "fw_spec": "1.0", "kind": "msg", "name": "EkfStatus",
  "fields": [{ "name": "x", "type": "float64" }, { "name": "updates", "type": "uint64" }],
  "constants": [] }
```

- msg 的欄位型別照 `.msg` 的寫法，包括 `geometry_msgs/Pose`、`float64[]`、`float64[3]`、`string<=10`。
- 會寫出 `msg/<Name>.msg`。和 D6 一樣，必要時補上 `CMakeLists.txt` 的 `rosidl_generate_interfaces` 與 `package.xml`。
- 套件就是專案自己的套件。

計畫 1.6d 的決定：
- **欄位型別**：基本型別；`string<=N`；`T[]`、`T[N]`、`T[<=N]`；別的套件寫成 `pkg/Name`，同一個套件只寫 `Name`。
- **常數**：`{name, type, value}`，寫成 `int32 MODE_AUTO=0`。
- **名稱規則**照 rosidl，在 `check` 就擋下來：msg 的名稱是 `^[A-Z][A-Za-z0-9]*$`；欄位是小寫字母開頭，只有小寫字母、數字與 `_`，不能有連續兩個 `_`，也不能以 `_` 結尾；常數全大寫。
- **預設值**：`.msg` 欄位的預設值（`float64 x 1.0`）不做，show 遇到時說明原因。
- **建置設定**照 ekf_nav 的寫法補上：
  - `CMakeLists.txt`：`find_package(rosidl_default_generators REQUIRED)`、`rosidl_generate_interfaces(${PROJECT_NAME} msg/<Name>.msg [DEPENDENCIES ...])`、`rosidl_get_typesupport_target(own_msgs_target ${PROJECT_NAME} rosidl_typesupport_cpp)`，並在 `fw_add_blocks` 的 `LIBRARIES` 加上 `${own_msgs_target}`。
  - `package.xml`：`buildtool_depend rosidl_default_generators`、`exec_depend rosidl_default_runtime`、`member_of_group rosidl_interface_packages`，用到的套件各加一個 `depend`。
  - 已經有 `rosidl_generate_interfaces` 時，只把檔案與 DEPENDENCIES 加進去；不是 fw 認得的寫法時不改，並說明原因。
- **驗證**：實際建置一次（`fw new` 的專案、一個 msg 與用到它的 block），記在驗證資料夾；常駐的建置測試放在 1.8 的差異測試。

計畫 1.6d 實作時的補充：
- 寫出的 `.msg` 第一行是 `# <Name>: written by fw scaffold.` 的註解，接著是常數、空一行、欄位。show 略過註解。
- 欄位型別寫 `<套件>/<Name>` 而套件是自己的時，fw 寫成 `<Name>`。同一個套件的訊息必須已經在 `msg/` 裡；訊息不能包含自己。
- 別的套件的訊息不在 `fw types` 裡時給 warning（BE12），因為只有 rosidl 建置時才找得到它。
- `derived.build` 列出 `rosidl_default_generators` 與欄位用到的套件。
- `package.xml` 的 rosidl 三行加在最後一個 `buildtool_depend` 之後；欄位用到的套件照現有的 `<depend>` 規則加。
- 1.6d 之後，fw_spec 1.2 的每個 kind 與鍵都寫得出來，`fw spec schema` 不再標 `*`。

```json
{ "fw_spec": "1.0", "kind": "file_validator", "name": "sqlite", "function": "sqlite_ok" }
```

這會寫出 `std::string sqlite_ok(const std::filesystem::path&)` 的空殼，以及 `FW_REGISTER_FILE_VALIDATOR("sqlite", &sqlite_ok)`。

計畫 1.5c 補充：
- 檔案位置是 `types/<名稱>_validator.cpp`。
- `name` 限字母、數字、`_`、`-`、`.`，因為它會寫進 C++ 字串與檔名。
- `function` 可以不寫，預設是「名稱（`-`、`.` 換成 `_`，轉小寫）加 `_ok`」。
- manifest 不記 validator，所以它只靠標準答案 2 驗證。

### 2.5 service（1.3，計畫 2a.1）

```json
{ "fw_spec": "1.3", "kind": "service", "name": "AddSrv", "namespace": "proj",
  "request": [{ "name": "a", "type": "int32" }, { "name": "b", "type": "float64", "init": 1.5 }],
  "response": [{ "name": "sum", "type": "float64" }] }
```

- 描述專案自己的行程內服務 struct（§4.3）：在 `types/<snake>.hpp` 寫出 `struct <Name> { struct Request { ... }; struct Response { ... }; };`，並以 `FW_REGISTER_TYPE(<ns>::<Name>::Request, "<pkg>/<Name>_Request")` 與 `_Response` 註冊兩筆型別。
- `request` 與 `response` 各自是 `array:field`，欄位規則與 `type` 相同（`name`、`type`、選填 `init`；不收參數專用欄位），兩邊的欄位名稱彼此獨立。
- 沒有 `id` 鍵：在 `CALLS` / `SERVES` 裡寫成 `{"cpp": "<pkg>::<Name>"}`。
- `fw spec show` 與 `fw spec list` 將成對的 `<Outer>::Request` 與 `<Outer>::Response` 註冊讀回為單一 `kind: "service"` 項目（要求兩個 ID 符合 `<pkg>/<Name>_Request` / `_Response` 且無 `wire`、`VIEW` 或 trait，外層 struct 只含 `Request` 與 `Response`，兩者本體全是成員宣告）。

## 3. 指令的輸入與輸出

### 3.1 `fw spec schema --json`

- 輸出標準的 JSON Schema（draft 2020-12）。
- 每個欄位另外帶 fw 的註記：對應的註冊、適用的 kind，以及一行說明。屬性面板照這些畫（BE11）。
- 結構由 JSON Schema 檢查；語意上的規則由 `check` 負責。
- 選單用的註記（2026-12-24）：`x-fw-when`（在哪些條件下適用）、`x-fw-values`（列舉每個值的說明、適用的 kind 與條件）、`x-fw-types`（收哪些型別）。它們只供編輯器決定列出什麼，判定仍是 `check`；`check_fw_spec.py` 逐條確認兩邊一致。整數都是個數，`minimum` 為 1。

### 3.2 `fw spec list --json`

```json
{ "fw_spec_list": 1, "items": [
  { "kind": "algorithm", "name": "Ekf", "file": "algorithms/Ekf/Ekf.cpp", "line": 118, "built": true, "readable": true, "why": null } ] }
```

### 3.3 `fw spec check [--json] [--stdin-files] [--root <project>]`

輸入從 stdin 讀：沒有 `--stdin-files` 時是一份 spec；有的話是 `{ "spec": {...}, "files": { "<路徑>": "<未存檔的內容>" } }`（1.3 和 `show` 一起做）。`--root` 指定專案，和其他指令相同。`--json` 的輸出如下：

```json
{
  "fw_spec_check": 1,
  "problems": [{ "severity": "error", "path": "/inputs/2/queue", "message": "QUEUE applies to a trigger or sync input" }],
  "spec": { "...": "the spec with what fw fills in" },
  "derived": {
    "actuator": false,
    "form": { "value": "class", "forced_by": "2 things start it" },
    "signatures": { "on_imu": "void on_imu(const sensor_msgs::msg::Imu& imu, const ekf_nav::EkfParams& params)" },
    "handlers": [{ "kind": "data", "method": "on_imu", "triggers": ["imu"], "uses": [{ "port": "params" }], "emits": ["state"], "always": true }],
    "can_add": ["eos", "configure", "activate", "deactivate", "cleanup", "safe_stop"],
    "matrix": { "on_imu": { "imu": ["trigger"], "odom": [], "params": ["uses", "optional"], "state": ["emits"] } },
    "writes": ["algorithms/Ekf/Ekf.cpp"],
    "files": { "algorithms/Ekf/Ekf.cpp": "// Ekf: written by fw scaffold.\n..." },
    "build": ["CMakeLists.txt: find_package(sensor_msgs REQUIRED)"],
    "manifest": { "name": "Ekf", "kind": "algorithm", "inputs": ["..."], "handlers": ["..."], "...": "..." }
  }
}
```

- `severity` 有三種：`error`、`warning`、`note`。BE12 的「型別不認得」屬於 `warning`。
  - 計畫 1.6a 起，fw 叫不出名字的型別 ID、找不到標頭的 `cpp` 都給 `warning`。有 warning 時仍然寫檔，exit 0。
  - 計畫 1.8c 起，fw 寫出的每個 `TODO_` 都有 warning：function 沒有東西啟動它（`PERIOD(TODO_period)`，路徑 `/period`）、幾個輸入裡沒給角色的（`/inputs/N/role`）、沒給存取的 resource（`/resources/N/access`）、沒給型別的埠（`.../type`）。寫出的檔有 `TODO_` 時一定有 warning；這樣的 spec 編譯時只會在 `TODO_` 那裡失敗（BE12，差異測試確認）。不寫 `TODO_` 的 warning 另有兩種：找不到標頭的 `cpp`，以及計畫 1.9 補上的 `fw types` 沒列出的 `.msg` ID（照 C++ 名稱與 `#include` 寫，套件裡沒有它時建置失敗；專案自己在 `msg/` 裡的不算）。
  - `problems` 先列第一個 error（若有），再列各個 warning；沒有 `--json` 時，warning 印在 stderr。
- `form.forced_by` 是它不能是 function 的原因；spec 寫明 `form: class` 時也給（2026-12-24），沒有原因時是 `null`。
- `signatures` 是 fw 寫出的每個函式與成員函式，與寫進檔案的文字相同。
- `handlers` 是註冊的每個處理函式，照 fw 的順序，function 本身與 `operator()` 也在內；每一筆是 spec 的 handler 加上 `always`：它由埠、`period` 或種類而來，spec 寫不寫都會有。`can_add` 是還能加入的 handler 種類。兩者在 handler 推導完之後就給，之後的檢查失敗也有（2026-12-24）。
- `matrix` 是 `handlers` 的每一列對每個埠「可以勾的格」。編輯器照它畫，自己不判斷（BE6）。function 用到、送出它的全部埠，只有 `optional` 可以勾。
  - 每格是這幾個字的清單：`trigger`（它自己的觸發埠）、`uses`、`optional`（latest 輸入可以寫成 `fw::Optional`）、`emits`。
  - 不能勾的格是空清單：別的 handler 的觸發埠；不送東西的 handler（緊急停止、`SAFE_STOP`、device 的 read 與 data、生命週期）的輸出；生命週期的 inout 埠。
  - 呼叫埠：reply handler 自己的那個是 `trigger`；會呼叫的 handler 可以 `uses`，資料結束、生命週期與 `SAFE_STOP` 不行。服務埠：只有它的 serve handler 是 `trigger`。（1.4c）
- `manifest` 是 `manifest_view(spec)`：這個 block 建置後在 manifest 裡的那一筆，見 §4。只有 block 才有（計畫 1.8b）。

### 3.4 `fw spec show <檔案>[#<名稱>] --json [--stdin-files]`

```json
{ "fw_spec_show": 1, "file": "algorithms/io/nav_ros.cpp", "items": [
  { "name": "nav_ros_out", "spec": { "...": "..." }, "why": null,
    "where": { "": { "line": 22, "col": 1 }, "/inputs/0": { "line": 23, "col": 12 } } } ] }
```

- `where` 是 spec 裡每個路徑在檔案中的位置，給編輯器跳到原始碼用。它不放在 spec 裡面，所以 spec 可以原封不動送回 fw。
- 讀不懂的註冊，`spec` 是 `null`，`why` 說明原因。
- ROS service 的 `srv` 解析出 ID 時只給 ID，不留檔案的寫法（例如 `using Trigger = std_srvs::srv::Trigger;`）：它的 C++ 由 fw 寫，check 只收 ID（計畫 1.8c，差異測試找到）。

### 3.5 `fw scaffold --spec <檔案或 -> [--json]`

- 寫檔，並照現在的格式印出 `fw scaffold: wrote ...`、`added ...`。
- 加 `--json` 時改輸出 `{ "wrote": [...], "added": [...], "left": [...] }`。

### 3.6 `fw spec apply`（2b）

- 輸入：從 stdin 讀修改後的 spec，加上要改的「檔案＋名稱」；有 `--stdin-files` 時是 `{ "spec", "files", "renames" }`。
- 只用指令時直接寫檔；`--edits` 只輸出修改，`--json` 寫檔並輸出。
- 輸出：`level`（`auto`、`listed`、`refused`）、`edits`（檔案、起訖的行與 byte 欄、新的文字）、`creates`、`renames`、`todo`、`unmodified_notes`、`added`、`problems`。
- 改名由 `--rename <舊>=<新>` 或 `renames` 說明，不猜（D5）；種類、名稱、ID 與形式不能改（BE7）。

## 4. manifest_view：spec 對到 manifest

用於標準答案 1。下表沒有列到的不比對：`{cpp}` 的值、`hints`、`form`、`on_error` 的名稱。

計畫 1.8b 的決定與實作（使用者決定放在 fw）：
- `manifest_view` 在 fw 裡，是 `fw spec check --json` 的 `derived.manifest`。形狀和 manifest 的 `blocks[]` 一筆相同（`write_block` 寫的鍵），由 check 推導後的 spec 算出，所以 fw 補上的 handler 也在裡面。
- 只給 spec 決定得了的部分。以下不給：
  - 只給 `cpp` 的型別：沒有 `type` 鍵，也不知道它是不是 FW_PARAMS 的 struct，所以沒有 `params` 鍵；
  - resource 的 `cow`、`store`：取決於型別本身；
  - `source`（檔案與行）、ROS 埠的 `defaults`。
- 以 `{cpp}` 給的值照原樣放成 `{"cpp": ...}`，不比對。
- 比對（`fw/tests/spec_cases.py` 的 `manifest_differences`）只比 `derived.manifest` 有的鍵：埠、呼叫、服務依名稱，handler 依 kind 與名稱，handler 的 uses 依埠，名稱的清單不管順序。
- 標準答案 1（ctest `fw_spec_build`）：語料寫進一個專案，用 colcon 建置一次並載入，比對每個 block。標準答案 3（ctest `fw_spec_show`，以及驗證資料夾的 ekf_nav）：show 讀出的 spec 拿掉 `file`、`namespace` 後交給 check，比對它的 `derived.manifest`。原本測試裡手寫的 block 對照已刪掉；params、hardware 與 type 仍照原樣比。

fs plugin 的生命週期回呼（`ON_CONFIGURE`、`ON_ACTIVATE`、`ON_DEACTIVATE`、`ON_CLEANUP`）也不比對。原因：它們存在 plugin 自己的 thunk 表裡（`plugin.hpp` 的 `hooks`），不在 descriptor 的 `handlers`。要讓 manifest 看得到，就得改 descriptor，那會升 ABI（BE13）。所以這幾個回呼靠標準答案 2 驗證。fs plugin 的 `ON`、`SERVES`、`ON_EOS` 有在 `handlers` 裡，照常比對。

標準答案 3 比對 fs plugin 用的是 tests/sample_ros_pkg 的 `Notes`（計畫 1.7 加上）：比 `prefix`、`one_instance`、輸入的 `coalesce`，以及 `ON_FILE_CHANGED` 對到 `watches_file`。

| spec | manifest（`write_block`） |
|---|---|
| `inputs[]` 的 name、`type.id`、role | `inputs[]` 的 name、type、trigger。inout 寫成 `trigger: latest` 加 `inout: true` |
| `inputs[].queue`、`watchdog` | `inputs[].queue`、`watchdog_ns` |
| `inputs[].max_wait`；data handler 的 `max_wait` | 觸發埠的 `inputs[].max_wait_ns` |
| `inputs[].init` | `inputs[].init: true` |
| `inputs[].coalesce` | `inputs[].coalesce`（BE13，計畫 1.7 加上） |
| 型別是 FW_PARAMS 的 latest 輸入 | `inputs[].params` 是該型別 |
| `outputs[]` 的 stream、guaranteed | `outputs[]` 的 stream、guaranteed |
| `outputs[].device` | 在 `safe_stop` handler 的 `emits` 裡 |
| `resources[]` | name、type；`write` 對應 access 不是 read；`nonblocking`；`file` 對應型別是 `fw::File` |
| `calls[]`、`serves[]` | `calls[]`（request、response、max_inflight、timeout_ns）、`serves[]` |
| handler：data、period、eos、configure、activate、deactivate、cleanup、reply、serve、safe_stop | 同名的 kind |
| handler：sync | 一個 data handler，triggers 是那一組 sync 埠 |
| handler：sync_timeout | 一個 data handler，帶 `sync_timeout_ns` |
| handler：emergency | 一個 data handler，帶 `emergency: true` |
| handler：read | device 的 handler 0，kind 是 period |
| handler：tick、start、running、halted | bt_tick、bt_start、bt_running、bt_halted |
| handler：file_changed | block 的 `watches_file`（BE13，計畫 1.7 加上） |
| function 形式與 `operator()` | 隱含的那一個 handler：名稱是 block 名稱或 `operator()`，USES 全部 latest 與資源，EMITS 全部輸出 |
| `inputs[].optional`（function 形式與 `operator()`，1.1） | 隱含的那一個 handler 的 `uses[].optional` |
| handler 的 `uses[].optional` | 同名 handler 的 `uses[].optional`（只比 latest 輸入；manifest 把 inout 埠也記成 optional） |
| `period.catchup`、period handler 的 `catchup` | handler 的 `period.catchup` |
| sync handler 的 `max_wait` | sync 那一組第一個埠的 `inputs[].max_wait_ns` |
| `calls[].srv`、`serves[].srv`（`.srv`） | `request` 是 `<id>_Request`，`response` 是 `<id>_Response` |
| `calls[].max_inflight`、`timeout` | 同名欄位；沒寫時是 1 與 1 s |
| reply、serve handler 的 `call`、`serve` | handler 的 `call_port`、`serve_port` |
| handler `uses` 裡的呼叫埠 | handler 的 `calls` |
| reply、serve handler 的 `max_wait` | `calls[]`、`serves[]` 的 `max_wait_ns` |
| `options` | `options`：`threads`（沒寫是 1）、`reentrant`、`restart_process`、`sync_exact`、`sync_slop_ns`、`max_wait_ns` |
| `options`、`prefix`、`one_instance` | 同名 |
| `ros_service_in.srv` | `calls[0]`（名為 `call`），request、response 是 `<id>_Request`、`<id>_Response`；有 `on_error` 時 `ros.service_error_reply: true` |
| `ros_service_out.srv` | `serves[0]`（名為 `serve`），request、response 同上（計畫 1.5a 補充） |
| `tf_output` | kind `ros_output`，`ros.tf_output: true` |
| `mcap_driver` | kind `driver`，另有一個 latest 輸入 `params`，型別 `fw::ros::McapPlay` |
| `kind` | kind 與 `bt_kind` |

## 5. `fw spec check` 檢查的規則（摘要）

完整的規則以 `register.hpp` 為準，差異測試（1.8）保證兩邊一致。這裡只列骨幹。

差異測試是 ctest `fw_spec_diff`（計畫 1.8c，只是測試）：fw 的測試、測試套件與 ekf_nav 裡能編譯的註冊，經 show 讀出後 check 都要接受；compile_fail 的案例，show 讀得懂的 check 都要拒絕（錯誤，或 `TODO_` 的 warning），只有失敗之處是 fw 自己寫的 C++（簽名、成員函式、埠寫在哪個子句）時例外，而且同一份 spec 由 fw 寫出的檔要能編譯。check 接受的完整 spec 能建置並載入，由 `fw_spec_build`（標準答案 1）確認。

- **每種 kind**：只能有 §1.1 表上列的部分。
- **function 形式**：只能有一個觸發來源；有兩個以上時，form 被迫是 class（記在 `derived`）。
- **有多個 handler 的 class**：
  - 每個 latest 輸入至少要被一個 handler USES；
  - 每個輸出至少要被一個 handler EMITS。
  - 少了在 C++ 是編譯錯誤，這裡會先說出來。
- **輸入選項**：sync 至少要有兩個；`INIT` 只用於 latest；`QUEUE` 只用於 trigger 與 sync。
- **致動者**（有寫 device 的輸出，或有 `safe_stop` handler 的 algorithm，計畫 1.8c）：
  - 要有命令（trigger）輸入；
  - `watchdog` 只能設在命令埠；
  - 不能有 `ON_EOS`；
  - `emergency` 至多一個。
- **device**：沒有資源；輸入只有 latest（參數）或 trigger（它要寫的）；有輸出就要有 `read` handler；`period` 不能有 `catchup`（`device.hpp` 在載入時拒絕，計畫 1.8b 的標準答案 1 找到 check 原本放行）。
- **driver**：只有 params 與輸出。
- **fs plugin**：
  - 寫入埠要有 `QUEUE`；
  - 回呼不接受 USES、EMITS；
  - `prefix` 只能用小寫字母、數字與底線。
- **BT leaf**：
  - 輸入只能是 latest 或 inout；
  - condition 不寫東西：沒有輸出，資源只能讀；
  - 不能用保留字當埠名。
- **handler**（計畫 1.4b）：
  - 每種 block 能有的 handler 種類（§1.1、§1.5）；每種至多一個，data 每個觸發埠一個；
  - `uses` 只能是 latest 輸入、BT 的 inout、資源；`emits` 只能是輸出，而且不送東西的 handler 不能有；
  - handler 的 `max_wait` 只用於 algorithm 的 data、sync handler，不能和觸發埠上的 `max_wait` 同時寫；
  - method 不能重複；有 handler 的 class，每個資源也要有 handler 用到。
- **呼叫與服務**（計畫 1.4c）：`srv` 是 `.srv`；reply、serve handler 指到存在的埠，每埠一個；每個呼叫埠都有 handler 用到。
- **options**（計畫 1.4c）：見 §1.6。
- **選項之間**：
  - `FW_REENTRANT` 只用於只有一個處理函式的 block；
  - `SYNC_EXACT` 與 `SYNC_SLOP` 互斥；
  - `NONBLOCKING` 只能搭配 read；
  - `read_write` 只用於 `fw::File`。
- **不歸 check 管的**：只能從圖上判斷的規則（例如生命週期用到的 latest 要接到有初值的來源）仍由 `fw check` 負責。

## 6. 驗證：與實際檔案對照

原型 tokenizer（scratchpad 的 `spec_probe.py`，是 1.3 的雛形）的做法：照前置處理器的切法讀每個註冊（只有小括號能分組，跳過字串與註解），再把每個子句與選項對到本草案的欄位。

**範圍**：共 161 個檔，涵蓋了每一種註冊。
- ekf_nav；
- `fw/tests` 全部；
- `fw/docs` concepts 與 reference 裡 45 段 C++ 範例。

各類的數量：algorithm（class 216、function 197）、BT（action 62、condition 19）、device 22、driver 61、mcap 5、fs plugin 16、ROS 邊界 33、params 27、hardware 9、type 85（cow 13、tile 11）、enum 5、validator 3。

**對不上的有 68 處，全部屬於預期之內**：

| 來源 | 為什麼對不上 | 處理 |
|---|---|---|
| `tests/compile_fail.cpp` | 本來就是故意寫錯的：`triger`、`QUEU`、`INPUT`、`REENTRANT`、`EMIT`、`RETRIES`；另外有含逗號的型別被切開成 `int>`，正好證實「只有小括號能分組」 | 讀不懂，照實報出 |
| `tests/test_eos_fuzz.cpp`、`test_ros_eos_fuzz.cpp` | 註冊裡用了測試自己的巨集（`FUZZ_Q`、`ZQ`、`ZOUT`） | 這正是 BE7 說的唯讀情況 |
| 文件裡的語法樣板 | 含 `[...]`、`...` 這類占位寫法 | 不是真的程式 |

**型別寫法的解析**：

| 解析方式 | 數量 |
|---|---|
| 內建型別 | 722 |
| 完整名稱 | 177 |
| 靠檔案裡的 `using` | 93 |
| 名稱宣告在同一個檔裡（33 個不同的名稱都逐一確認過） | 94 |
| 宣告在別處（測試與文件片段） | 47 |
| 文件語法樣板裡的占位字（`Type [` 等） | 4 |

「同一個檔裡」與「別處」這兩類要靠 `fw types` 依 namespace 挑出唯一的候選；挑不出來就只留 `cpp`（§0.2）。（計畫 1.5a 補充：`fw types` 只讀 `params/` 與 `types/`，所以 show 另外認得同一個檔自己註冊的型別，見計畫的 1.5a 紀錄。）

**這次沒有驗證到的**：
- `#if` 包住的註冊（`compile_fail.cpp` 就是這樣）：原型不判斷 `#if`，1.3 要偵測並標成讀不懂；
- handler 的簽名：2b；
- 語意規則：1.8。

## 7. 本草案自己做的決定（2026-11-30 使用者確認）

1. 觸發埠也列在 `inputs` 裡（role 是 trigger），handler 用名稱指到它。註冊裡 trigger 埠寫在 `ON` 內、sync 埠寫在 `ON_SYNC` 內，這個位置由 fw 決定，不必寫在 spec 裡。
2. 寫 device 的輸出，就是在輸出上設 `device: true`。`SAFE_STOP` 的 EMITS 由它決定，不另外寫。
3. `bt_stateful` 保留為一種 kind，因為框架裡有 `BtKind::stateful`，CLI 也有這個 kind。
4. 型別一律寫成物件 `{ id, cpp }`，不提供字串簡寫。
5. 時間用 ns 表示；產生程式時寫成 `std::chrono::...(n)`，取能整除的最大單位。
6. 欄位型別與 params 的欄位名稱都照 manifest 的寫法（§0.4、§2.1）。`int32` 寫成 `int`、`float64` 寫成 `double`。
7. `cow: true`、`tile` 都依宣告順序列出全部成員（框架規定）。
8. 只寫在函式本體、不在註冊裡的東西放在 `hints`，不讀回；目前只有 driver 的迴圈週期。
9. handler 用到呼叫埠時，產生的簽名第一個參數是 `fw::Context&`。spec 不記錄 handler 有沒有 `fw::Context&`。
10. `fw spec schema` 輸出標準的 JSON Schema，再加上 fw 的註記。
11. 2a 每次新建只寫一個註冊、一個檔。一個檔裡有多個註冊（例如 `nav_ros.cpp`）的情況，只會在讀取和 2b 修改時出現。
12. 預設的檔案位置。前五項照 scaffold 現在的寫法：

    | 種類 | 位置 |
    |---|---|
    | algorithm、BT leaf | `algorithms/<name>/<name>.cpp` |
    | driver、mcap driver | `drivers/<name>/<name>.cpp` |
    | device | `devices/<name>/<name>.cpp` |
    | params、hardware | `params/<snake>.hpp` |
    | type、enum | `types/<snake>.hpp`；有 store 時另有 `.cpp`。新型別的 adapter 寫在同一個標頭；替既有型別加 adapter 時另有 `_ros.hpp` |
    | ROS 邊界 | `algorithms/<name>/<name>.cpp` |
    | fs plugin | `filesystem/plugins/<name>/<name>.cpp` |
    | file validator | `types/<snake>_validator.cpp` |
    | msg | `msg/<Name>.msg` |

    `fw_add_blocks()` 只收 `drivers/`、`algorithms/`、`devices/`、`types/`、`params/`、`filesystem/plugins/` 這幾個資料夾。
13. 指令名稱：`fw spec schema | list | check | show | apply`，以及 `fw scaffold --spec`（BE4）。

## 8. 版本紀錄

| 版本 | 日期 | 變更 |
|---|---|---|
| 1.0 | 2026-11-30 | 凍結（§7） |
| 1.1 | 2026-11-30 | 輸入加上 `optional`（§1.2）：function 形式與 `operator()` 的 latest 輸入寫成 `fw::Optional<const T&>`。計畫 1.4b 讀 ekf_nav 的 SpeedPid 時發現 1.0 寫不出來，使用者確認後加上。新增選填欄位，照 BE2 升次版本 |
| 1.2 | 2026-11-30 | 欄位型別可以寫成 `{id, cpp}`，保留檔案的寫法（§0.4），例如 ekf_nav 的 C 陣列 `double cov[9]`；欄位的 `default`、`init` 可以是 JSON 陣列（§0.3）。計畫 1.6 的設計草案提出，使用者確認。新增寫法，照 BE2 升次版本 |
| 1.3 | 2026-12-01 | 新增 `kind: "service"`（鍵 `request`、`response`），產生並讀回專案自己的服務 struct（§2.5）；`fw spec check --json` 補上 `--stdin-files` 與 `derived.files` 檔案預覽；`fw scaffold --spec` 補上 `--json`。計畫 2a.1 使用者確認 D1–D2。新增選填欄位與 kind，照 BE2 升次版本 |
