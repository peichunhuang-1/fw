[fw 教學](../README.md) › 參考

# spec：以 JSON 描述 block 與型別

spec 是 `fw scaffold` 要產生的東西的 JSON 寫法（`fw_spec` 1.4）：一份 spec 描述一個註冊或一個 struct，例如一個 block 的種類、埠、handler 與選項，或一個參數結構的欄位。旗標能說的它都能說，旗標說不了的（handler、埠與 block 的選項、型別的選項）它也能說。fw editor 與 Claude Code 都用它。

這些指令讀寫 spec：

| 指令 | 作用 |
|---|---|
| `fw scaffold --spec <檔案 \| -> [--json]` | 依 spec 建立新檔 |
| `fw spec check [--json] [--stdin-files]` | 從 stdin 讀一份 spec，說明 fw 會怎麼寫它、寫不寫得出來；不寫檔 |
| `fw spec show <檔案>[#<名稱>] [--json] [--stdin-files]` | 把檔案裡的註冊讀成 spec；唯讀 |
| `fw spec list [--json] [--stdin-files]` | 列出專案裡每個註冊與 struct |
| `fw spec apply <檔案>[#<名稱>] [--rename <舊>=<新>]... [--json] [--edits] [--stdin-files]` | 從 stdin 讀修改後的 spec，改寫既有的註冊或 struct |
| `fw spec schema [--json]` | 每種 kind 能用的鍵；`--json` 是 JSON Schema |

三種用途：**建立新檔**、**讀出既有的檔**，以及**修改既有的檔**（只改寫不同的部分，見 [fw spec apply](#fw-spec-apply)）。

## 一個例子

```bash
fw scaffold FilterParams --kind params --field gain:double=0.5
cat > smooth.json <<'EOF'
{ "fw_spec": "1.2", "kind": "algorithm", "name": "Smooth",
  "inputs": [{ "name": "imu", "type": { "id": "sensor_msgs/msg/Imu" }, "role": "trigger" },
             { "name": "params", "type": { "id": "demo::FilterParams" }, "role": "latest" }],
  "outputs": [{ "name": "out", "type": { "id": "sensor_msgs/msg/Imu" } }] }
EOF
fw spec check < smooth.json        # fw spec check: it writes algorithms/Smooth/Smooth.cpp
fw scaffold --spec smooth.json
```

`fw scaffold --spec` 寫出 `algorithms/Smooth/Smooth.cpp`，並和旗標一樣補上 `CMakeLists.txt` 與 `package.xml` 需要的套件：

```cpp
namespace {
void Smooth(const sensor_msgs::msg::Imu& imu, const demo::FilterParams& params, sensor_msgs::msg::Imu& out) {
    // TODO: the block's work
}
}  // namespace

FW_REGISTER_ALGORITHM(Smooth,
    INPUTS(("imu", sensor_msgs::msg::Imu, trigger), ("params", demo::FilterParams, latest)),
    OUTPUTS(("out", sensor_msgs::msg::Imu)));
```

`fw spec show algorithms/Smooth/Smooth.cpp --json` 讀回同一份 spec（加上 `file` 與 `form`）。

## 外層（`spec`）

一份 spec 是一個 JSON 物件，以嚴格的 JSON（RFC 8259）讀取：註解、結尾多一個逗號、單引號字串都是錯誤。各 kind 能用的鍵如下，用在別的 kind 是錯誤；`fw spec schema` 也列出這張表。

數字寫進 C++ 時，用讀回來仍是同一個數的最短寫法：`1.50` 寫成 `1.5`，`1e3` 寫成 `1000.0`。整數照給的寫。

| 鍵 | 用於 | 意義 |
|---|---|---|
| `fw_spec` | 全部 | 版本，寫成「主.次」，例如 `"1.4"`。fw 讀任何 1.x |
| `kind` | 全部 | 種類，見[種類](#種類kind) |
| `name` | 全部 | block：函式或 class 的名稱，也是註冊的名稱。struct：C++ 名稱，不含 namespace |
| `file` | 全部 | 檔案的位置。新建時可以不寫；寫了就必須是 fw 放的位置（見下表）。讀出時一定有 |
| `namespace` | params、hardware、type、enum、service | struct 的 namespace；新建的一律是套件的 namespace |
| `form` | algorithm、bt_action、bt_condition | `function` 或 `class`。不寫時由 fw 決定，見[形式](#形式) |
| `inputs` | algorithm、BT leaf、device、fs_plugin、ros_output、tf_output | 輸入，見[輸入](#輸入input) |
| `outputs` | algorithm、bt_action、bt_stateful、device、driver、mcap_driver、fs_plugin、ros_input | 輸出，見[輸出](#輸出output) |
| `resources` | algorithm、BT leaf | 共享資源，見[資源](#資源resource) |
| `calls` | algorithm | 它呼叫的服務，見[呼叫](#呼叫call) |
| `serves` | algorithm、fs_plugin | 它提供的服務，見[服務](#服務serve) |
| `handlers` | algorithm、BT leaf、device、fs_plugin | class 的處理函式，見[handler](#handlerhandler) |
| `period` | algorithm、device | 計時器：啟動沒有觸發輸入的 function；device 在 group 外讀取的週期。見[週期](#週期period) |
| `options` | algorithm、bt_action、bt_stateful | block 的選項，見[選項](#選項options) |
| `params` | driver、fs_plugin | 參數結構（`PARAMS(T)`），一個型別 |
| `prefix` | fs_plugin | URI 的前綴，也是資料夾名稱（`PREFIX("x")`） |
| `one_instance` | fs_plugin | 一個檔案在整張圖裡只有一個實例（`ONE_INSTANCE`） |
| `srv` | ros_service_in、ros_service_out | 服務的 `.srv`，一個只給 `id` 的型別 |
| `on_error` | ros_service_in | 圖內的呼叫失敗時，替外部呼叫者寫回應的函式名稱 |
| `hints` | driver | 只用在新檔本體的提示，不寫進註冊，讀不回來，見[提示](#提示hints) |
| `id` | type、enum | 型別 ID，`<套件>/<名稱>`；新建時可以不寫 |
| `fields` | params、hardware、type、msg | 欄位，見[欄位](#欄位field) |
| `groups` | params | 參數群組的選項，見[群組](#群組group) |
| `wire` | type | 跨行程框時改用的 `.msg`（`FW_REGISTER_TYPE` 的第三個參數），一個只給 `id` 的型別 |
| `adapter` | type | `true`：在新型別的標頭寫出它與 `wire` 之間的 TypeAdapter |
| `view` | type | tap 錄下它的方式（`VIEW(msg, &fn)`），見[view](#viewview) |
| `cow` | type | `true`：寫時複製（`FW_COW_TYPE`），依宣告順序列出全部成員 |
| `tile` | type | `"checked"` 是 `FW_TILE_TYPE`，`"unchecked"` 是 `FW_TILE_UNCHECKED` |
| `store` | type | `true`：可以存進 `data://`，寫出 `fw_save`、`fw_load` 的空殼 |
| `values` | enum | 列舉的名稱，依序 |
| `constants` | msg | `.msg` 的常數，見[常數](#常數constant) |
| `request` | service | 服務的 `struct Request` 欄位，見[欄位](#欄位field) |
| `response` | service | 服務的 `struct Response` 欄位，見[欄位](#欄位field) |
| `function` | file_validator | 檢查檔案的函式；不寫時是 `<snake>_ok`，例如 `RunDb` 的 `run_db_ok` |
| `derived` | 全部 | `fw spec check` 推導出的結果；送回 fw 時忽略 |

新建時 fw 把檔案放在固定的位置：

| 種類 | 位置 |
|---|---|
| algorithm、BT leaf、ROS 邊界 | `algorithms/<name>/<name>.cpp` |
| driver、mcap_driver | `drivers/<name>/<name>.cpp` |
| device | `devices/<name>/<name>.cpp` |
| fs_plugin | `filesystem/plugins/<name>/<name>.cpp` |
| params、hardware | `params/<snake>.hpp` |
| type、enum、service | `types/<snake>.hpp`；有 `view` 或 `store` 時另有 `types/<snake>.cpp` |
| file_validator | `types/<snake>_validator.cpp` |
| msg | `msg/<Name>.msg` |

## 種類（`kind`）

| kind | 註冊 | 形式 | 可以有的部分 |
|---|---|---|---|
| `algorithm` | `FW_REGISTER_ALGORITHM`、`_CLASS` | function 或 class | inputs、outputs、resources、calls、serves、handlers、period、options |
| `bt_action` | `FW_REGISTER_BT_ACTION`、`_CLASS` | function 或 class | inputs（latest、inout）、outputs、resources、options（只有 threads）；class 時有 handlers（tick） |
| `bt_stateful` | `FW_REGISTER_BT_ACTION_CLASS`，帶 `ON_START`、`ON_RUNNING`、`ON_HALTED` | 一律 class | 同 bt_action；handlers 是 start、running、halted |
| `bt_condition` | `FW_REGISTER_BT_CONDITION`、`_CLASS` | function 或 class | inputs（latest）、resources（read）；class 時有 handlers（tick） |
| `device` | `FW_REGISTER_DEVICE` | 一律 class | inputs（latest 是參數，trigger 是它要寫的）、outputs（它讀的）、handlers（read、data、生命週期）、period |
| `driver` | `FW_REGISTER_DRIVER` | 一律 function | params、outputs、hints |
| `mcap_driver` | `FW_REGISTER_MCAP_DRIVER` | 沒有程式 | outputs |
| `fs_plugin` | `FW_REGISTER_FS_PLUGIN` | 一律 class | prefix、one_instance、params、inputs（寫入的埠）、outputs、serves、handlers |
| `ros_input` | `FW_REGISTER_ROS_INPUT` | 沒有程式 | outputs |
| `ros_output`、`tf_output` | `FW_REGISTER_ROS_OUTPUT`、`FW_REGISTER_TF_OUTPUT` | 沒有程式 | inputs（trigger） |
| `ros_service_in` | `FW_REGISTER_ROS_SERVICE_IN` | 只有錯誤處理函式 | srv、on_error |
| `ros_service_out` | `FW_REGISTER_ROS_SERVICE_OUT` | 沒有程式 | srv |
| `params` | `FW_PARAMS` | struct | namespace、fields、groups |
| `hardware` | `FW_HARDWARE` | struct | namespace、fields |
| `type` | `FW_REGISTER_TYPE` | struct | namespace、id、fields、wire、adapter、view、cow、tile、store |
| `enum` | `FW_ENUM` | `enum class` | namespace、id、values |
| `msg` | `rosidl_generate_interfaces` | `.msg` 檔 | fields、constants |
| `service` | 兩筆 `FW_REGISTER_TYPE`（`Request`、`Response`） | 巢狀 struct | namespace、request、response |
| `file_validator` | `FW_REGISTER_FILE_VALIDATOR` | 一個函式 | function |

- **致動者**不是一種 kind：algorithm 有輸出設了 `device: true`，或有 `safe_stop` handler，就是致動者（[Device 與致動者](../concepts/device.md)）。它一律是 class，fw 為它寫 `SAFE_STOP`。
- **ROS 邊界與 mcap driver** 只有註冊，topic、服務名稱與檔案都寫在圖上。ROS output、TF output 的輸入都是 trigger；埠的型別要能走 ROS（`.msg`，或註冊時帶 `.msg` 形式的型別）。
- **fs plugin** 的回呼第一個參數都是 `fw::PluginContext&`，沒有 `uses`、`emits`，以 `ctx.emit` 送出；每個寫入的埠都要有 `queue`。
- **msg** 寫出 `msg/<Name>.msg`，並在 `CMakeLists.txt` 與 `package.xml` 補上 rosidl 的設定（[資料型別](../concepts/types.md)）。

### 形式

- 沒寫 `form` 時：有 handler、呼叫或服務，是致動者，或者啟動它的來源有兩個以上（trigger 輸入、sync 輸入的組、`period`），就是 class，否則是 function。`fw spec check` 的 `derived.form.forced_by` 說明它為什麼不能是 function，寫明 `"form": "class"` 時也一樣。
- **function**：一個函式，參數依序是 inputs、resources、outputs。啟動它的來源只能有一個。
- **只有一個處理函式的 class**：寫明 `"form": "class"` 而且不寫處理資料的 handler 時，處理函式是 `operator()`，成員可以保留狀態；`handlers` 只列生命週期等回呼。
- **有多個 handler 的 class**：每個啟動來源各有一個 handler。spec 沒寫的，fw 補上自己的。

## 型別（`type`）與數值

埠、資源、服務與 `params` 的型別都寫成物件：

| 鍵 | 意義 |
|---|---|
| `id` | 型別 ID，`fw types` 列出的寫法：`fw/float64`、`sensor_msgs/msg/Imu`、`demo/Goal`。FW_PARAMS 與 FW_HARDWARE 結構的 ID 就是 C++ 名稱，例如 `demo::FilterParams`，不在 namespace 裡的只有名稱 |
| `cpp` | C++ 的寫法，照原樣寫進檔案 |

- 只給 `id` 就夠了：C++ 名稱與 `#include` 由 `fw types` 決定。
- 只給 `cpp` 時照原樣寫，`#include` 由 `fw types` 以這個名稱找；找不到就不加，`check` 給 warning。專案自己的服務 struct（帶 `Request`、`Response`）就這樣寫，例如 `{"cpp": "demo::AddSrv"}`。
- `fw spec show` 讀出時，`cpp` 是檔案的寫法，`id` 是 fw 由它推出的 ID（內建型別、完整名稱、檔案裡的 `using`、檔案的 namespace）。只有檔案的寫法和 fw 會寫的不同時，才保留 `cpp`。
- ROS 服務的 `srv` 與 type 的 `wire` 只收 `id`：它們的 C++ 由 fw 寫。

### 數值（`cpp`）

| 寫法 | 意義 |
|---|---|
| 字面值 | JSON 的數字、`true`/`false`、字串 |
| `{"cpp": "..."}` | 一段 C++，照原樣寫進檔案，只有建置時才檢查。讀出時遇到常數或運算式就用這種，例如 `INIT(ekf_nav::EkfState{})` |
| 時間 | ns 的整數，或 `{"cpp": ...}`；`MAX_WAIT` 另外可以寫 `"unbounded"`。寫進檔案時是 `std::chrono::<單位>(n)`，取能整除的最大單位 |

`{"cpp": ...}` 物件只有一個鍵：

| 鍵 | 意義 |
|---|---|
| `cpp` | C++ 原文，一行 |

### 欄位的型別

params、hardware、type 的欄位型別寫成字串（或寫成 `{"id": ..., "cpp": ...}`，保留檔案的寫法）：

| 寫法 | C++ |
|---|---|
| `bool`、`string` | `bool`、`std::string` |
| `float32`、`float64` | `float`、`double` |
| `int8`…`int64`、`uint8`…`uint64` | `int32` 是 `int`，其他是 `std::int64_t` 這類 |
| `T[]` | `std::vector<T>` |
| `T[N]` | `std::array<T, N>` |
| 型別 ID | 另一個 struct、`.msg` 或列舉 |
| `{"cpp": "..."}` | 照寫，例如 `fw::TiledMap<std::int64_t, Tile>` |

後綴由左往右套：`float64[3][]` 是 `std::vector<std::array<double, 3>>`。C 陣列 `double cov[9]` 讀成 `{"id": "float64[9]", "cpp": "double[9]"}`，寫回時仍是 C 陣列。list 的值寫成 JSON 陣列，例如 `[1, 0, 0]`。

msg 的欄位照 `.msg` 的寫法：`float64`、`string<=16`、`T[]`、`T[N]`、`T[<=N]`，別的套件的訊息寫成 `geometry_msgs/Pose`，同一個套件的只寫名稱。

## 埠

同一個 block 裡，輸入、輸出、資源、呼叫、服務的名稱彼此不能重複；BT leaf 的埠不能叫 `name`、`child`、`children`。陣列的順序就是註冊與參數的順序。

### 輸入（`input`）

```json
{ "name": "gps", "type": { "id": "sensor_msgs/msg/NavSatFix" }, "role": "trigger", "queue": { "depth": 16, "policy": "drop_oldest" } }
```

| 鍵 | 註冊 | 限制 |
|---|---|---|
| `name` | 埠的名稱 | 必填 |
| `type` | 埠的型別 | |
| `role` | `trigger`、`latest`、`sync`、`inout` | `inout` 只用於 BT leaf。不寫時：只有一個輸入、class 或 device 是 trigger，BT leaf 是 latest；其他寫成 `TODO_trigger_or_latest` |
| `queue` | `QUEUE(n, policy)`，見[佇列](#佇列queue) | 只用於 trigger 與 sync；fs plugin 的寫入埠一定要有 |
| `max_wait` | 埠上的 `MAX_WAIT(t)` | 只用於 algorithm 的 trigger 輸入 |
| `init` | `INIT(v)` | 只用於 latest |
| `coalesce` | `COALESCE` | 只用於 fs plugin 的寫入埠 |
| `optional` | 參數寫成 `fw::Optional<const T&>` | 只用於 latest，而且只用於只有一個處理函式的 block；有 handler 的 class 改寫在 handler 的 `uses` |
| `watchdog` | `WATCHDOG("埠", t)` | 只用於致動者的命令埠 |

觸發的埠也列在 `inputs` 裡，handler 用名稱指到它。埠寫在註冊的哪個子句由 fw 決定：function 與 `operator()` 全部放 `INPUTS`；有多個 handler 的 class，latest 放 `INPUTS`、trigger 放 `ON`、sync 放 `ON_SYNC`、緊急停止的輸入放 `ON_EMERGENCY`。

### 輸出（`output`）

| 鍵 | 註冊 | 限制 |
|---|---|---|
| `name` | 埠的名稱 | 必填 |
| `type` | 埠的型別 | |
| `stream` | `STREAM(n)` | |
| `guaranteed` | `GUARANTEED` | 只用於 fs plugin |
| `device` | 寫 device 的輸出，`SAFE_STOP` 送出它的停止值 | 只用於 algorithm |

### 資源（`resource`）

| 鍵 | 註冊 | 限制 |
|---|---|---|
| `name` | 埠的名稱 | 必填 |
| `type` | 資源的型別 | |
| `access` | `read`、`write`、`read_write` | `read_write` 只用於 `fw::File`；`fw::File` 是 `read` 或 `read_write`。不寫時寫成 `TODO_read_or_write` |
| `nonblocking` | `NONBLOCKING` | 只用於 `read`，不用於 `fw::File` |

### 呼叫（`call`）

| 鍵 | 註冊 | 限制 |
|---|---|---|
| `name` | 呼叫埠的名稱 | 必填 |
| `srv` | 服務的型別：`.srv` 的 `id`（`<套件>/srv/<名稱>`），或專案自己的服務 struct 的 `cpp` | 必填 |
| `max_inflight` | `MAX_INFLIGHT(n)` | 不寫時是 1 |
| `timeout` | `TIMEOUT(t)` | 不寫時是 1 s |

每個呼叫埠都要有 handler 用到它（寫在 `uses`；fw 自己寫的 handler 會用到每個呼叫埠），也有一個 `reply` handler 處理回覆；spec 沒寫時 fw 補上 `on_<埠>_reply`。只有 class 能呼叫（[呼叫連線](../concepts/calls.md)）。

### 服務（`serve`）

| 鍵 | 註冊 | 限制 |
|---|---|---|
| `name` | 服務埠的名稱 | 必填 |
| `srv` | 服務的型別，同呼叫 | 必填 |

每個服務埠有一個 `serve` handler；spec 沒寫時 fw 補上 `on_<埠>`。

## handler（`handler`）

```json
{ "kind": "data", "method": "on_imu", "triggers": ["imu"], "uses": [{ "port": "params" }], "emits": ["state"], "max_wait": "unbounded" }
```

| 鍵 | 意義 |
|---|---|
| `kind` | handler 的種類，見下表。必填 |
| `method` | 成員函式的名稱；不寫時用 fw 的名稱：`on_<觸發埠>`、`on_synced`、`on_period`、`on_eos`、`on_configure`；有幾組 sync 時是 `on_<埠>_<埠>` 與 `on_<埠>_<埠>_timeout`；device 是 `write_<埠>`、`read`、`open`、`close`；致動者是 `safe_stop`；BT 是 `tick`、`start`、`running`、`halted` |
| `triggers` | data 與 emergency：觸發它的那一個埠。sync 與 sync_timeout：那一組的 sync 埠，依輸入的順序；只有一組時可以不寫，見[幾組 sync](#幾組-sync) |
| `period` | period handler 的週期（`ON_PERIOD(t, ...)`） |
| `catchup` | period handler：錯過的週期補跑，而不是跳過 |
| `timeout` | sync_timeout handler 等待一組 sync 的時間（`SYNC_TIMEOUT(t, ...)`） |
| `sync_exact` | sync handler：這一組自己的 `SYNC_EXACT`。和 `sync_slop` 互斥；都不寫時照 `options` 的 |
| `sync_slop` | sync handler：這一組自己的 `SYNC_SLOP(t)` |
| `uses` | 用到的 latest 輸入、資源與呼叫埠（`USES(...)`），見[uses](#usesuse) |
| `emits` | 會送出的輸出（`EMITS(...)`） |
| `max_wait` | data、sync handler：觸發埠的 `MAX_WAIT`；reply、serve handler：呼叫埠、服務埠的 `MAX_WAIT` |
| `call` | reply handler 處理回覆的呼叫埠 |
| `serve` | serve handler 處理請求的服務埠 |

handler 沒寫 `uses`、`emits`，就是不用、不送。產生的成員函式，參數依下表的順序排：

| kind | 子句 | 用於 | 參數 |
|---|---|---|---|
| `data` | `ON` | algorithm、device（寫入）、fs_plugin（寫入） | 觸發 → uses → emits |
| `sync` | `ON_SYNC` | algorithm | 每個 sync 埠 → uses → emits |
| `sync_timeout` | `SYNC_TIMEOUT` | algorithm | 每個 sync 埠的 `fw::Optional` → uses → emits |
| `period` | `ON_PERIOD` | algorithm | uses → emits |
| `eos` | `ON_EOS` | algorithm（不含致動者）、fs_plugin | uses → emits |
| `configure`、`activate`、`deactivate`、`cleanup` | `ON_CONFIGURE` 等 | 全部有 handler 的 kind | uses |
| `reply` | `CALLS` | algorithm | `const fw::Reply<Srv>&` → uses → emits |
| `serve` | `SERVES` | algorithm、fs_plugin | Request → `fw::Responder<Srv>` → uses → emits |
| `emergency` | `ON_EMERGENCY` | 致動者 | 觸發 → uses；回傳 `bool` |
| `safe_stop` | `SAFE_STOP` | 致動者 | `fw::StopReason` → uses → 寫 device 的輸出 |
| `read` | `ON_READ` | device | `fw::ReadContext&` → uses |
| `tick` | `ON_TICK` | bt_action、bt_condition | uses → emits；回傳 `fw::bt::Status` |
| `start`、`running`、`halted` | `ON_START` 等 | bt_stateful | uses → emits |
| `file_changed` | `ON_FILE_CHANGED` | fs_plugin | `fw::PluginContext&` |

- handler 用到呼叫埠，就是它會呼叫：簽名的第一個參數是 `fw::Context&`。
- `SAFE_STOP` 與 `ON_HALTED` 用到的 latest 輸入一定是 `fw::Optional`：沒寫 `optional` 時 fw 補上。
- 某個啟動來源沒有 handler 時，fw 寫上自己的：用到全部 latest、資源與呼叫埠，送出全部輸出。device 的 `open`、`close` 與 fs plugin 的 `configure` 只在完全沒寫 `handlers` 時補上；寫成 `"handlers": []` 就是不要它們。
- handler 的順序由 fw 決定，和 spec 裡的順序無關。

### 幾組 sync

一個 sync handler 配對一組輸入。有幾組時，每個 sync handler 以 `triggers` 寫出自己的那一組，每組可以有自己的配對方式與逾時（[幾組 sync](../concepts/algorithm-class.md#幾組-sync)）：

```json
"handlers": [
  { "kind": "sync", "triggers": ["left", "right"], "emits": ["pose"], "sync_exact": true },
  { "kind": "sync", "triggers": ["wheel", "gyro"], "emits": ["pose"], "sync_slop": 5000000 },
  { "kind": "sync_timeout", "triggers": ["wheel", "gyro"], "timeout": 200000000 }
]
```

- 一組至少兩個 sync 輸入，一個輸入只在一組裡。
- 沒寫 `triggers` 的 sync handler 配對其他 sync handler 沒有寫到的輸入，所以最多一個可以不寫。沒有任何 sync handler 寫到的輸入，由 fw 補上一個 handler 配對。
- sync_timeout handler 的 `triggers` 和它所等的那一組相同；只有一組時可以不寫。

### uses（`use`）

| 鍵 | 意義 |
|---|---|
| `port` | latest 輸入、BT 的 inout 埠、資源或呼叫埠的名稱。必填 |
| `optional` | 只用於 latest：參數寫成 `fw::Optional`，沒有值時也會執行 |

## block 的其他部分

### 週期（`period`）

| 鍵 | 意義 |
|---|---|
| `period` | 週期，ns。必填 |
| `catchup` | 錯過的週期補跑。device 的週期不能有 |

### 選項（`options`）

`OPTIONS(...)` 寫在註冊的最後（[選項](../concepts/basics.md#執行緒與重入)）：

| 鍵 | 註冊 | 限制 |
|---|---|---|
| `threads` | `THREADS(n)` | 至少 1，不寫時是 1。BT leaf 只有這一項 |
| `reentrant` | `FW_REENTRANT` | 只用於只有一個處理函式的 block（function、`operator()`） |
| `restart_process` | `RESTART_PROCESS` | |
| `sync_exact` | `SYNC_EXACT` | 和 `sync_slop` 互斥；block 要有 sync 輸入。sync handler 自己寫的優先 |
| `sync_slop` | `SYNC_SLOP(t)` | block 要有 sync 輸入。sync handler 自己寫的優先 |
| `max_wait` | block 的 `MAX_WAIT(t)` | |

### 佇列（`queue`）

| 鍵 | 意義 |
|---|---|
| `depth` | 最多放幾筆，至少 1。必填 |
| `policy` | 滿了丟哪一筆：`drop_oldest` 或 `drop_newest`。必填 |

### 提示（`hints`）

| 鍵 | 意義 |
|---|---|
| `loop_period` | driver 迴圈的週期：寫成新檔本體裡的 `ctx.sleep_period(...)`。讀不回來 |

## 欄位（`field`）

```json
{ "name": "max_speed", "type": "float64", "default": 1.5, "min": 0, "max": 5, "unit": "m/s", "group": "motion" }
```

| 鍵 | 註冊 | 用於 |
|---|---|---|
| `name` | 成員的名稱 | 全部，必填 |
| `type` | 成員的型別，見[欄位的型別](#欄位的型別) | 全部，必填 |
| `default` | 成員的初始值與 `DEFAULT(v)` | params |
| `init` | 成員的初始值 | type |
| `min`、`max` | `RANGE(min, max)`，兩個一起給 | params 的數字或數字的 list |
| `desc` | `DESC("...")` | params、hardware |
| `key` | `KEY("k")`：YAML 的鍵不是成員名稱時 | params、hardware |
| `unit` | `UNIT("m")` | params（任意文字）；hardware 的數字必填，照 `fw/units.hpp` |
| `group` | 所屬的 `GROUP` | params |

- **params** 的欄位是數字、bool、string 與它們的 list，或另一個 FW_PARAMS 結構。同一群組的欄位排在一起。
- **hardware** 的欄位是數字（一定有 `unit`）、一層數字的 list、bool 或 string；沒有 `default`、`min`、`max`、`group`（[來自機器人的硬體參數](../concepts/params.md#來自機器人的硬體參數)）。
- **type** 的欄位不限型別。沒給值的數字寫 `= 0`、bool 寫 `= false`。
- **msg** 的欄位只有 `name` 與 `type`。

### 群組（`group`）

| 鍵 | 註冊 | 意義 |
|---|---|---|
| `name` | `GROUP("g", ...)` | 群組的名稱，必填 |
| `persist` | `PERSIST(ask \| never)` | 改了之後是否詢問要不要存回檔案；預設 `ask` |
| `apply_immediate` | `APPLY(immediate)` | 提出的值立即套用 |

有欄位用到、卻沒列在 `groups` 裡的群組，選項用預設值；列了卻沒有欄位用到的群組是錯誤。

### view（`view`）

| 鍵 | 意義 |
|---|---|
| `msg` | tap 錄下的 `.msg`，一個只給 `id` 的型別。必填 |
| `fn` | 由型別算出那個 `.msg` 的函式，`ns::fn`；fw 在標頭宣告它，在 `types/<snake>.cpp` 寫出空殼。必填 |

`view` 與 `wire` 不能同時給。

### 常數（`constant`）

| 鍵 | 意義 |
|---|---|
| `name` | 常數的名稱，全大寫。必填 |
| `type` | `bool`、`byte`、`char`、`float32`、`float64`、`int8`…`int64`、`uint8`…`uint64`、`string`、`wstring` 之一。必填 |
| `value` | 值，一個 JSON 字面值。必填 |

## 指令

### fw spec check

從 stdin 讀一份 spec。加 `--json` 時輸出：

```json
{
  "fw_spec_check": 1,
  "problems": [],
  "spec": { "fw_spec": "1.4", "kind": "algorithm", "name": "Smooth", "file": "algorithms/Smooth/Smooth.cpp", "form": "function", "...": "..." },
  "derived": {
    "actuator": false,
    "form": { "value": "function", "forced_by": null },
    "signatures": { "Smooth": "void Smooth(const sensor_msgs::msg::Imu& imu, const demo::FilterParams& params, sensor_msgs::msg::Imu& out)" },
    "handlers": [{ "kind": "data", "method": "Smooth", "triggers": ["imu"], "uses": [{ "port": "params" }], "emits": ["out"], "always": true }],
    "can_add": ["eos", "configure", "activate", "deactivate", "cleanup", "safe_stop"],
    "matrix": { "Smooth": { "imu": ["trigger"], "params": ["optional"], "out": [] } },
    "manifest": { "name": "Smooth", "kind": "algorithm", "inputs": ["..."], "handlers": ["..."], "...": "..." },
    "writes": ["algorithms/Smooth/Smooth.cpp"],
    "build": ["sensor_msgs"]
  }
}
```

| 欄位 | 內容 |
|---|---|
| `problems` | 第一個錯誤（若有），再列各個 warning：`severity`（`error` 或 `warning`）、`path`（spec 裡的 JSON pointer）、`message` |
| `spec` | fw 讀到的 spec，補上它決定的部分（`file`、`form`、fw 寫的 handler）。原封不動送回 `fw spec check` 時結果相同。有錯誤時是 `null` |
| `derived.actuator` | 是不是致動者 |
| `derived.form` | function 或 class，以及不能是 function 的原因 |
| `derived.signatures` | fw 寫出的每個函式與成員函式，和檔案裡的文字相同 |
| `derived.handlers` | 註冊的每個處理函式，包括 function 本身與 `operator()`：鍵同 [handler](#handlerhandler)。`always` 是 `true` 的由埠、週期或種類而來，隨它出現與消失 |
| `derived.can_add` | 還能加入的 handler 種類（function 加入後成為 class） |
| `derived.matrix` | 每個處理函式對每個埠「可以勾的格」：`trigger`、`uses`、`optional`、`emits` 的清單；不能勾的是空清單 |
| `derived.manifest` | 這個 block 建置後在套件 manifest 裡的那一筆（`fw manifest` 的 `blocks[]` 的形狀），只給 spec 決定得了的部分：只給 `cpp` 的型別、資源的 `cow` 與 `store`、`source`、ROS 埠的預設值不給；`{cpp}` 的值照原樣放。只有 block 有 |
| `derived.writes` | 它會寫的檔 |
| `derived.files` | 各個將寫出檔案的完整文字預覽（`{ "<相對路徑>": "<內容>" }`） |
| `derived.build` | 型別需要的 ROS 套件與其他 fw 套件，`fw scaffold` 會補進 `CMakeLists.txt` 與 `package.xml` |

有錯誤時結束碼是 1，只有 warning 時是 0。加 `--stdin-files` 時，從 stdin 讀 `{"spec": {...}, "files": {"<路徑>": "<內容>"}}` 以一併讀入編輯器尚未存檔的標頭與 `.msg`。沒有 `--json` 時，warning 印在 stderr，最後一行說明它會寫哪個檔，或第一個錯誤在哪裡。`fw spec check` 不寫任何檔。

### fw spec show 與 fw spec list

`fw spec show <檔案>` 把檔案裡的每個註冊讀成 spec；`#<名稱>` 只讀那一個。加 `--json` 時：

```json
{ "fw_spec_show": 1, "file": "algorithms/Smooth/Smooth.cpp", "items": [
  { "kind": "algorithm", "name": "Smooth", "file": "algorithms/Smooth/Smooth.cpp", "line": 12, "col": 1,
    "readable": true, "why": null, "spec": { "...": "..." },
    "where": { "": { "line": 12, "col": 1 }, "/inputs/0": { "line": 13, "col": 12 } } } ] }
```

- `where` 是 spec 裡每個路徑在檔案中的行與欄。它不在 spec 裡面，所以 spec 可以原封不動送回 fw。
- 讀不懂的註冊，`readable` 是 `false`、`spec` 是 `null`，`why` 說明原因：專案自己的巨集、被 `#if` 包住，或 spec 沒有地方放的寫法（例如明寫數值的 enum）。
- `fw spec list` 列出專案每個註冊與 struct：`kind`、`name`、`file`、`line`、`readable`、`why`，block 另有 `built`（是否已建置）。
- 兩者都加 `--stdin-files` 時，從 stdin 讀 `{"files": {"<路徑>": "<內容>"}}`，用這些內容代替檔案（編輯器還沒存檔的內容）。

### fw scaffold --spec

`fw scaffold --spec <檔案>` 或 `--spec -`（stdin）依 spec 寫檔，輸出和旗標的 `fw scaffold` 相同（`wrote ...`、`added ...`），warning 印在 stderr；加 `--json` 時改輸出 `{"wrote": [...], "added": [...], "left": [...]}`。spec 有錯誤時不寫任何檔，結束碼為 1。可以加 `--root <專案>`；和其他旗標一起給是用法錯誤。

### fw spec apply

`fw spec apply <檔案>[#<名稱>]` 從 stdin 讀修改後的 spec，與檔案裡的註冊比較，只改寫不同的部分；處理函式的本體一律保留，沒有不同時檔案不變。目前的 spec 由 `fw spec show` 取得。

- 種類、名稱、型別 ID 與形式（function、class）不能改。
- 改名要以 `--rename <舊>=<新>` 說明，否則是移除舊的、加入新的。埠的新名稱一併寫進用到這個 block 的圖與樹檔。
- class 的輸入宣告在 `ON(...)`、`ON_SYNC(...)` 裡時，spec 若只剩一個 trigger 輸入（或一個 sync 組）而沒有給它 handler，會拒絕修改，否則這個輸入會消失。`problems` 寫出要放進 `handlers` 的內容（照檔案裡原有的），補上後再套用一次。
- spec 沒寫 `handlers`，或漏了一定要有的 handler（觸發它的輸入、device 的讀取、`SAFE_STOP`），而檔案裡有自己的，會拒絕修改，否則 fw 會換成空的。`problems` 列出檔案裡的 handler。要拿掉自己加的 handler（例如 `ON_CONFIGURE`），寫出其他的就好；沒有其他的就寫 `"handlers": []`。
- `fw spec check --edit <檔案>[#<名稱>]` 檢查修改後的 spec 能不能用，不寫檔。
- `--edits` 輸出將做的修改（JSON）而不寫檔；`--json` 寫檔並輸出同樣的內容。加 `--stdin-files` 時從 stdin 讀 `{"spec": {...}, "files": {...}, "renames": [{"from": "...", "to": "..."}]}`。

| 欄位 | 內容 |
|---|---|
| `level` | `auto`：全部自動完成。`listed`：註冊與簽名已改寫，`todo` 列出本體中要手動修改的地方。`refused`：不能這樣改，`problems` 說明原因，結束碼為 1 |
| `edits`、`creates` | 每一處修改：檔案、起訖的行與欄、新的文字；以及新建的檔案 |
| `renames` | 改名的埠與欄位 |
| `todo`、`unmodified_notes` | 要手動處理的地方，以及沒有一併更新的檔案 |
| `added` | 補進 `CMakeLists.txt` 與 `package.xml` 的內容 |

### fw spec schema

列出每種 kind 能用的鍵；`--json` 輸出 JSON Schema（draft 2020-12）。編輯器的頁面照它畫，所以每個鍵除了 `description`，還有這些註記：

| 註記 | 意義 |
|---|---|
| `x-fw-clause` | 對應的子句 |
| `x-fw-kinds` | 這個鍵適用的 kind |
| `x-fw-when` | 只在這些條件成立時適用：同一個物件其他鍵的值，或 spec 裡某個路徑（以 `/` 開頭）的值。例如 `queue` 只用於 `role` 是 trigger 或 sync 的輸入 |
| `x-fw-why` | `x-fw-when` 的某個條件不成立時，為什麼不能用：編輯器把它變灰並寫出這句，沒有這個註記的就不顯示。例如 `sync_exact` 為 true 時的 `sync_slop` |
| `x-fw-values` | 列舉的每個值：說明，以及它適用的 kind、條件與原因（同上）。型別的鍵則列出 `fw types` 沒有的型別，例如資源的 `fw/File` |
| `x-fw-types` | 依 kind 列出收哪些型別：型別 ID（`.msg` 形式是它的型別也收，例如 `geometry_msgs/msg/TransformStamped` 也收 `fw/TransformStamped`），或 `params`（FW_PARAMS 結構）、`message`（`.msg`）、`wire`（能跨框的型別）、`srv`（`.srv`）、`service`（`.srv` 或專案自己的服務 struct） |
| `default` | 沒有給這個鍵時的值，而它也是列舉的值之一：編輯器把它標成預設，選它就是不給。例如 `persist` 的 `ask` |

## 嚴格與不完整

- **嚴格**：不認得的鍵、用在別的 kind 的鍵、型別不對的值都是錯誤，訊息指出 JSON pointer 與原因；只報第一個錯誤。
- **不完整**：spec 可以先不給某些部分，fw 照樣寫檔，在那裡寫上 `TODO_` 開頭的名稱，不修改就無法建置。`fw spec check` 對每個 `TODO_` 給 warning，指出 spec 裡沒給的地方：

| warning 的位置 | fw 寫出的 |
|---|---|
| `/period` | 沒有東西啟動的 function：`PERIOD(TODO_period)` |
| `/inputs/N/role` | 幾個輸入裡沒給角色的：`TODO_trigger_or_latest` |
| `/resources/N/access` | 沒給存取方式的資源：`TODO_read_or_write` |
| `.../type` | 沒給型別的埠：`TODO_type`；fw 叫不出名字的型別 ID：`TODO_` 加上 ID |

  另外兩種 warning 不寫 `TODO_`：只給 `cpp` 而找不到標頭的型別，照原樣寫、沒有 `#include`；`fw types` 沒列出的 `.msg` ID（例如拼錯的名稱），照它的 C++ 名稱與 `#include` 寫，套件裡沒有它時建置失敗。專案自己在 `msg/` 裡的訊息不算，rosidl 會建置它。warning 不擋寫檔，結束碼為 0；檔案只會在這些地方編譯失敗。
- 只能從圖上判斷的規則（例如生命週期用到的 latest 要接到有初值的來源）不歸 spec 管，仍由 `fw check` 負責。

## 版本

| 版本 | 變更 |
|---|---|
| 1.0 | 第一版 |
| 1.1 | 輸入加上 `optional` |
| 1.2 | 欄位型別可以寫成 `{id, cpp}`；欄位的值可以是 JSON 陣列 |
| 1.3 | 新增 `service` 種類（`request`、`response`）；`check` 支援 `--stdin-files` 與 `derived.files` 預覽；`scaffold --spec` 支援 `--json` |
| 1.4 | 幾組 sync：sync handler 的 `triggers` 可以是一部分的 sync 輸入，並加上 `sync_exact`、`sync_slop`；sync_timeout handler 的 `triggers` 說明是哪一組 |

新增選填的鍵升次版本，改名、改意義或刪除鍵升主版本。fw 讀任何 1.x；主版本不同時拒絕。

## 例子：ekf_nav 的 WheelMotors

`fw spec show algorithms/WheelMotors/WheelMotors.cpp` 讀出的致動者（`spec`）：

```json
{ "fw_spec": "1.2", "kind": "algorithm", "name": "WheelMotors", "file": "algorithms/WheelMotors/WheelMotors.cpp", "form": "class",
  "inputs": [
    { "name": "hw", "type": { "id": "ekf_nav::DriveGeometry" }, "role": "latest" },
    { "name": "cmd", "type": { "id": "ekf_nav/WheelSpeeds" }, "role": "trigger", "watchdog": 50000000 },
    { "name": "estop", "type": { "id": "std_msgs/msg/Bool" }, "role": "trigger" } ],
  "outputs": [{ "name": "out", "type": { "id": "ekf_nav/MotorCommand" }, "device": true }],
  "handlers": [
    { "kind": "data", "method": "on_cmd", "triggers": ["cmd"], "uses": [{ "port": "hw" }], "emits": ["out"] },
    { "kind": "emergency", "method": "on_estop", "triggers": ["estop"] },
    { "kind": "safe_stop", "method": "safe_stop" } ] }
```

`hw` 是 FW_HARDWARE 結構，所以 ID 是它的 C++ 名稱；`WATCHDOG("cmd", std::chrono::milliseconds(50))` 讀成 50000000 ns；`out` 寫 device，所以 `SAFE_STOP` 送出它的停止值。
